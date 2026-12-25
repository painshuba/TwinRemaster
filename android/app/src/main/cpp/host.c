/* The Android side of the machine: the frame loop, sound, the two screens and input, behind
 * dev.twinnative.Native. One game per process (the dispatcher's caches are static): GameActivity has a
 * process of its own and ends it when the game is closed.
 *
 * Threads: `machine` runs the DS and paces it to 59.83 Hz; `present` copies finished frames to the two
 * windows, so a slow display never holds up the machine; AAudio's callback takes sound from a ring. */
#include <aaudio/AAudio.h>
#include <android/log.h>
#include <android/native_window_jni.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <jni.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>
#include "../../../../../aot/aot.h"
#include "../../../../../runtime/nds.h"
#include "../../../../../runtime/hd.h"

#define TAG "TwinRemaster"
#define LOG(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)
#define FRAME_NS 16715114LL             /* 263 lines of 2130 cycles at 33.513982 MHz */

/* ---- files ---- */
static size_t mapped(size_t n) { size_t p = (size_t)sysconf(_SC_PAGESIZE); return (n + p - 1) / p * p + p; }
/* read-only, with a zero page after the end */
static u8 *map_file(const char *path, u32 *len) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    struct stat st;
    if (fd < 0) return 0;
    u8 *b = MAP_FAILED;
    if (!fstat(fd, &st) && st.st_size > 0 && st.st_size <= 0x20000000) {
        size_t n = (size_t)st.st_size;
        b = mmap(0, mapped(n), PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (b != MAP_FAILED && mmap(b, n, PROT_READ, MAP_PRIVATE | MAP_FIXED, fd, 0) == MAP_FAILED) { munmap(b, mapped(n)); b = MAP_FAILED; }
        *len = (u32)n;
    }
    close(fd);
    return b == MAP_FAILED ? 0 : b;
}

/* ---- the game ---- */
static Nds *g;
static Pack pack;
static char learned_path[512];
static pthread_t machine_th, present_th;
static atomic_int running, paused, parked, fast, volume_off;
static atomic_uint in_keys, in_touch;       /* touch: bit 31 down, x in 8-15, y in 0-7 */
static atomic_int fps10, load10;            /* frames per second and share of the frame time used, times 10 */

/* ---- sound: a ring from the machine to AAudio, 32768 Hz to 48000 Hz ---- */
#define RING 8192u
static s16 ring[RING][2];
static _Atomic u32 ring_w, ring_r;
static AAudioStream *stream;
static double rpos;                         /* the callback's place between two ring frames */
static s16 last[2];

static void ring_push(const s16 *f, u32 n) {
    u32 w = atomic_load_explicit(&ring_w, memory_order_relaxed), room = RING - (w - atomic_load_explicit(&ring_r, memory_order_acquire));
    if (n > room) n = room;
    for (u32 i = 0; i < n; i++) { ring[(w + i) % RING][0] = f[2 * i]; ring[(w + i) % RING][1] = f[2 * i + 1]; }
    atomic_store_explicit(&ring_w, w + n, memory_order_release);
}

static aaudio_data_callback_result_t audio_cb(AAudioStream *st, void *user, void *out, int32_t n) {
    s16 *o = out;
    u32 r = atomic_load_explicit(&ring_r, memory_order_relaxed), have = atomic_load_explicit(&ring_w, memory_order_acquire) - r;
    /* the display and sound clocks drift apart: play up to 0.5% faster or slower to keep about 50 ms waiting */
    double drift = ((double)have - 1640.0) / 1640.0 * 0.005;
    drift = drift > 0.005 ? 0.005 : drift < -0.005 ? -0.005 : drift;
    double step = 32768.0 / AAudioStream_getSampleRate(st) * (1.0 + drift);
    int mute = atomic_load(&volume_off);
    for (int32_t i = 0; i < n; i++) {
        for (rpos += step; rpos >= 1.0 && have; rpos -= 1.0, have--, r++) { last[0] = ring[r % RING][0]; last[1] = ring[r % RING][1]; }
        if (rpos >= 1.0) rpos -= (double)(int)rpos;         /* nothing left: hold, fading out */
        const s16 *nx = have ? ring[r % RING] : last;
        for (int c = 0; c < 2; c++) o[2 * i + c] = mute ? 0 : (s16)(last[c] + (nx[c] - last[c]) * rpos);
        if (!have) { last[0] = (s16)(last[0] * 63 / 64); last[1] = (s16)(last[1] * 63 / 64); }
    }
    atomic_store_explicit(&ring_r, r, memory_order_release);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

static atomic_int audio_lost;
static void audio_err(AAudioStream *st, void *user, aaudio_result_t e) { atomic_store(&audio_lost, 1); }     /* headphones in or out: reopened by the machine thread */

static void audio_close(void) { if (stream) { AAudioStream_requestStop(stream); AAudioStream_close(stream); stream = 0; } }
static void audio_open(void) {
    AAudioStreamBuilder *b;
    audio_close();
    atomic_store(&audio_lost, 0);
    if (AAudio_createStreamBuilder(&b) != AAUDIO_OK) return;
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setChannelCount(b, 2);
    AAudioStreamBuilder_setSampleRate(b, 48000);
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setUsage(b, AAUDIO_USAGE_GAME);
    AAudioStreamBuilder_setDataCallback(b, audio_cb, 0);
    AAudioStreamBuilder_setErrorCallback(b, audio_err, 0);
    aaudio_result_t e = AAudioStreamBuilder_openStream(b, &stream);
    AAudioStreamBuilder_delete(b);
    if (e != AAUDIO_OK) { stream = 0; LOG("no sound: %s", AAudio_convertResultToText(e)); return; }
    AAudioStream_setBufferSizeInFrames(stream, AAudioStream_getFramesPerBurst(stream) * 3);
    AAudioStream_requestStart(stream);
}

/* ---- the screens ---- */
#define SCALE 4         /* whole-pixel enlargement before the display's own smooth scaling: sharp pixels at any size */
static pthread_mutex_t win_mu = PTHREAD_MUTEX_INITIALIZER, frame_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t frame_cv = PTHREAD_COND_INITIALIZER;
static ANativeWindow *win[2];
static u32 shown[2][SCREEN_W * SCREEN_H];
static u32 frame_no;

static void blit(ANativeWindow *w, const u32 *src) {
    ANativeWindow_Buffer b;
    if (ANativeWindow_lock(w, &b, 0)) return;
    if (b.width >= SCREEN_W * SCALE && b.height >= SCREEN_H * SCALE)
        for (int y = 0; y < SCREEN_H; y++) {
            u32 *d = (u32 *)b.bits + (size_t)y * SCALE * (size_t)b.stride;
            for (int x = 0; x < SCREEN_W; x++) {
                u32 p = src[y * SCREEN_W + x], q = 0xFF000000u | (p & 0xFF) << 16 | (p & 0xFF00) | (p >> 16 & 0xFF);   /* ARGB word to R, G, B, X bytes */
                for (int k = 0; k < SCALE; k++) d[x * SCALE + k] = q;
            }
            for (int k = 1; k < SCALE; k++) memcpy(d + (size_t)k * (size_t)b.stride, d, SCREEN_W * SCALE * 4);
        }
    ANativeWindow_unlockAndPost(w);
}

/* a remastered picture: R G B X bytes already, 1, 2 or 4 times the DS's size */
static void blit_hd(ANativeWindow *w, const u32 *src, int scale) {
    ANativeWindow_Buffer b;
    if (ANativeWindow_lock(w, &b, 0)) return;
    int k = SCALE / scale, W = SCREEN_W * scale;
    if (b.width >= SCREEN_W * SCALE && b.height >= SCREEN_H * SCALE)
        for (int y = 0; y < SCREEN_H * scale; y++, src += W) {
            u32 *d = (u32 *)b.bits + (size_t)y * (size_t)k * (size_t)b.stride;
            if (k == 1) { memcpy(d, src, (size_t)W * 4); continue; }
            for (int x = 0; x < W; x++) for (int j = 0; j < k; j++) d[x * k + j] = src[x];
            for (int j = 1; j < k; j++) memcpy(d + (size_t)j * (size_t)b.stride, d, SCREEN_W * SCALE * 4);
        }
    ANativeWindow_unlockAndPost(w);
}
static void picture_ready(void) { pthread_mutex_lock(&frame_mu); frame_no++; pthread_cond_signal(&frame_cv); pthread_mutex_unlock(&frame_mu); }

static void *present(void *arg) {
    static u32 mine[2][SCREEN_W * SCREEN_H];
    u32 seen = 0;
    setpriority(PRIO_PROCESS, 0, -4);
    for (;;) {
        pthread_mutex_lock(&frame_mu);
        while (atomic_load(&running) && frame_no == seen) pthread_cond_wait(&frame_cv, &frame_mu);
        seen = frame_no;
        memcpy(mine, shown, sizeof mine);
        pthread_mutex_unlock(&frame_mu);
        if (!atomic_load(&running)) return 0;
        pthread_mutex_lock(&win_mu);
        for (int i = 0; i < 2; i++) {
            int scale = 0;
            const u32 *p = win[i] ? hd_acquire(i, &scale) : 0;
            if (p) blit_hd(win[i], p, scale);
            else if (win[i]) blit(win[i], mine[i]);
            if (win[i]) hd_release();
        }
        pthread_mutex_unlock(&win_mu);
    }
}

/* ---- the machine ---- */
static s64 now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000000LL + t.tv_nsec; }
static void sleep_until(s64 t) { struct timespec s = {t / 1000000000LL, t % 1000000000LL}; while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &s, 0) == EINTR) {} }

static void learn(Cpu *c, u32 pc, u32 thumb) {      /* code discovery missed: the next build compiles it */
    FILE *f = fopen(learned_path, "a");
    if (f) { fprintf(f, "%d %08x %s\n", c->arch == 5 ? 9 : 7, pc, thumb ? "t" : "a"); fclose(f); }
}

/* ---- the right cores ----
 * On the AYN Thor, Android keeps a game on the three small cores whenever another window counts as the top app,
 * and a busy game then misses frames (measured by the Peanuts Native project). So the machine's thread asks for
 * the larger ones itself: when it is out of the top-app group, or needs most of the frame time. When neither holds
 * it gives them back, which saves battery. */
static int out_of_top_app(void) {
    char b[512] = "";
    int fd = open("/proc/self/cgroup", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    ssize_t n = read(fd, b, sizeof b - 1);
    close(fd);
    b[n > 0 ? n : 0] = 0;
    return strstr(b, ":cpu:/") != 0 && !strstr(b, "top-app");
}
/* the threads that draw the remastered picture (hd.c names them) go where the machine goes */
static void place_drawing(const cpu_set_t *to) {
    DIR *d = opendir("/proc/self/task");
    for (struct dirent *e; d && (e = readdir(d));) {
        char path[80], name[32] = "";
        int tid = atoi(e->d_name);
        if (tid <= 0) continue;
        snprintf(path, sizeof path, "/proc/self/task/%d/comm", tid);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        if (fgets(name, sizeof name, f) && !strncmp(name, "hd-draw", 7)) sched_setaffinity(tid, sizeof *to, to);
        fclose(f);
    }
    if (d) closedir(d);
}
static void place(int load_pct) {
    static cpu_set_t large, all;
    static int state;                       /* 0 not looked, 1 free, 2 on the large cores, -1 the cores don't differ or can't be read */
    if (!state) {
        int n = (int)sysconf(_SC_NPROCESSORS_CONF);
        long khz[64] = {0}, top = 0;
        CPU_ZERO(&large); CPU_ZERO(&all);
        for (int c = 0; c < n && c < 64; c++) {
            char path[80];
            snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", c);
            FILE *f = fopen(path, "r");
            if (f) { if (fscanf(f, "%ld", &khz[c]) != 1) khz[c] = 0; fclose(f); }
            if (khz[c] > top) top = khz[c];
            CPU_SET(c, &all);
        }
        for (int c = 0; c < n && c < 64; c++) if (top && khz[c] * 4 >= top * 3) CPU_SET(c, &large);
        state = !CPU_COUNT(&large) || CPU_EQUAL(&large, &all) ? -1 : 1;
        fprintf(stderr, "cores: %d of %d are large ones, up to %ld MHz\n", CPU_COUNT(&large), n, top / 1000);
    }
    if (state < 0) return;
    int away = out_of_top_app(), want = away || load_pct > 60 || (state == 2 && load_pct > 35);
    /* asked again while it holds: Android resets it when the app changes group, and a parked core refuses */
    if (away) place_drawing(&large);
    if (want) { if (!sched_setaffinity(0, sizeof large, &large) && state != 2) { state = 2; fprintf(stderr, "cores: on the large ones (%d%% of a frame%s)\n", load_pct, away ? ", not the top app" : ""); } }
    else if (state == 2 && !sched_setaffinity(0, sizeof all, &all)) { state = 1; place_drawing(&all); fprintf(stderr, "cores: free again\n"); }
}

/* Android 13's performance hints: the system raises the clocks as soon as frames take too long, not when it
 * notices by itself. Looked up at run time, as the app also runs on Android 11 and 12. */
static struct { void *session; int (*target)(void *, int64_t); int (*report)(void *, int64_t); } hint;
static void hint_open(void) {
    void *h = dlopen("libandroid.so", RTLD_NOW);
    if (!h) return;
    void *(*get)(void) = (void *(*)(void))dlsym(h, "APerformanceHint_getManager");
    void *(*create)(void *, const int32_t *, size_t, int64_t) = (void *(*)(void *, const int32_t *, size_t, int64_t))dlsym(h, "APerformanceHint_createSession");
    hint.target = (int (*)(void *, int64_t))dlsym(h, "APerformanceHint_updateTargetWorkDuration");
    hint.report = (int (*)(void *, int64_t))dlsym(h, "APerformanceHint_reportActualWorkDuration");
    void *m = get && create && hint.target && hint.report ? get() : 0;
    int32_t tid = (int32_t)gettid();
    hint.session = m ? create(m, &tid, 1, FRAME_NS) : 0;
    fprintf(stderr, "performance hints: %s\n", hint.session ? "on" : "not on this device");
}

/* ---- when it crashes ----
 * The log gets the place in the game, which a system crash report cannot name. Then the usual handling goes on. */
static const int crash_sig[5] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT};
static struct sigaction crash_old[5];
static int crash_fd = 2;
static void crash(int sig, siginfo_t *si, void *uc) {
    static atomic_int once;
    int k = 0;
    while (k < 4 && crash_sig[k] != sig) k++;
    if (!atomic_exchange(&once, 1)) {
        char m[900];
        uintptr_t pc = 0;
#if defined(__aarch64__)
        pc = (uintptr_t)((ucontext_t *)uc)->uc_mcontext.pc;
#endif
        u32 key = 0; int cpu = 0, n;
        n = snprintf(m, sizeof m, "\nCRASH: signal %d, address %p, host pc %p (library at %p)\n", sig, si ? si->si_addr : 0, (void *)pc, (void *)(uintptr_t)crash);
        if (pack_where(&pack, (void *)pc, &key, &cpu)) n += snprintf(m + n, sizeof m - (size_t)n, "in compiled ARM%d code, block %08x (%s)\n", cpu, key & ~1u, key & 1 ? "Thumb" : "ARM");
        for (int i = 0; g && i < 2; i++) {
            const Cpu *c = i ? &g->arm7 : &g->arm9;
            n += snprintf(m + n, sizeof m - (size_t)n, "ARM%d:", i ? 7 : 9);
            for (int r = 0; r < 16; r++) n += snprintf(m + n, sizeof m - (size_t)n, " %08x", c->r[r]);
            n += snprintf(m + n, sizeof m - (size_t)n, " t%u mode %x\n", c->t, c->mode);
        }
        if (write(crash_fd, m, (size_t)n) < 0) {}
    }
    sigaction(sig, &crash_old[k], 0);       /* returning runs the instruction again: now the system's handler gets it */
    if (!si || si->si_code <= 0) raise(sig);
}
static void crash_watch(void) {
    struct sigaction a;
    memset(&a, 0, sizeof a);
    a.sa_sigaction = crash;
    a.sa_flags = SA_SIGINFO | SA_ONSTACK;
    crash_fd = fileno(stderr);
    for (int i = 0; i < 5; i++) sigaction(crash_sig[i], &a, &crash_old[i]);
}

static void *machine(void *arg) {
    setpriority(PRIO_PROCESS, 0, -8);
    audio_open();
    hint_open();
    s64 next = now_ns(), mark = next, busy = 0, worst = 0, late = 0, logged = next;
    int frames = 0, was_fast = 0;
    for (u32 n = 1; atomic_load(&running); n++) {
        if (atomic_load(&paused)) {
            save_flush(g);
            if (stream) AAudioStream_requestPause(stream);
            atomic_store(&parked, 1);
            while (atomic_load(&running) && atomic_load(&paused)) usleep(10000);
            atomic_store(&parked, 0);
            if (stream) AAudioStream_requestStart(stream);
            next = mark = now_ns(); busy = 0; frames = 0;
            continue;
        }
        if (atomic_load(&audio_lost)) audio_open();
        s64 t0 = now_ns();
        u32 t = atomic_load(&in_touch);
        g->keys = (u16)(atomic_load(&in_keys) & 0xFFF);
        g->touch_down = t >> 31;
        if (t >> 31) { g->touch_x = t >> 8 & 0xFF; g->touch_y = t & 0xFF; }
        hd_apply();
        nds_run_frame(g);
        int ff = atomic_load(&fast);
        s16 snd[1024 * 2];
        for (u32 k; (k = nds_audio_take(g, snd, 1024)) != 0;) { if (!ff || n % 4 == 0) ring_push(snd, k); if (k < 1024) break; }
        if (!ff || n % 4 == 0) {
            pthread_mutex_lock(&frame_mu);
            memcpy(shown, g->fb, sizeof shown);
            if (!hd_on) frame_no++;         /* else the remastered picture says when it is ready */
            pthread_cond_signal(&frame_cv);
            pthread_mutex_unlock(&frame_mu);
        }
        if (n % 120 == 0) save_flush(g);        /* does nothing unless the game wrote to its chip */
        s64 t1 = now_ns();
        busy += t1 - t0; frames++;
        if (t1 - t0 > worst) worst = t1 - t0;
        if (t1 - t0 > FRAME_NS) late++;
        if (hint.session) {
            if (ff != was_fast) hint.target(hint.session, ff ? FRAME_NS / 4 : FRAME_NS);
            hint.report(hint.session, t1 - t0);
        }
        was_fast = ff;
        if (t1 - mark > 500000000LL) {
            atomic_store(&fps10, (int)(frames * 10000000000LL / (t1 - mark)));
            atomic_store(&load10, (int)(busy * 1000 / (frames * FRAME_NS)));
            place(ff ? 100 : atomic_load(&load10) / 10);
            if (t1 - logged > 10000000000LL) {      /* what a slow game's log needs */
                u32 hd_f, hd_ns, hd_t;
                hd_stats(&hd_f, &hd_ns, &hd_t);
                fprintf(stderr, "frame %u: %.1f fps, %.0f%% of a frame, worst %.1f ms, %lld late, interpreted %llu + %llu, remastered %u pictures (%.1f ms), %u textures\n", n, atomic_load(&fps10) / 10.0, atomic_load(&load10) / 10.0,
                        (double)worst * 1e-6, (long long)late, (unsigned long long)g->arm9.interp_insns, (unsigned long long)g->arm7.interp_insns, hd_f, hd_ns * 1e-6, hd_t);
                logged = t1; worst = 0; late = 0;
            }
            mark = t1; busy = 0; frames = 0;
        }
        if (g->arm9.stop && g->arm7.stop) break;
        next += ff ? FRAME_NS / 4 : FRAME_NS;
        if (t1 > next + 3 * FRAME_NS) next = t1;        /* far behind: don't rush to catch up */
        else sleep_until(next);
    }
    audio_close();
    nds_shutdown(g);
    return 0;
}

/* ---- dev.twinnative.Native ---- */
#define FN(ret, name) JNIEXPORT ret JNICALL Java_dev_twinnative_Native_##name
static void copy(JNIEnv *e, jstring s, char *out, size_t n) {
    out[0] = 0;
    const char *c = s ? (*e)->GetStringUTFChars(e, s, 0) : 0;
    if (c) { snprintf(out, n, "%s", c); (*e)->ReleaseStringUTFChars(e, s, c); }
}

/* Compiles a ROM. A line about the result, or "!" and what went wrong. */
FN(jstring, build)(JNIEnv *e, jclass k, jstring jrom, jstring jpack, jstring jlearned) {
    char rom[512], out[512], lrn[512], msg[300], err[200];
    copy(e, jrom, rom, sizeof rom); copy(e, jpack, out, sizeof out); copy(e, jlearned, lrn, sizeof lrn);
    u32 n = 0;
    u8 *d = map_file(rom, &n);
    if (!d) return (*e)->NewStringUTF(e, "!the ROM cannot be opened");
    PackStats st;
    s64 t = now_ns();
    if (pack_build(d, n, out, lrn, &st, err, sizeof err)) snprintf(msg, sizeof msg, "!%s", err);
    else snprintf(msg, sizeof msg, "%u instructions compiled in %.1f s", st.native + st.stepped, (double)(now_ns() - t) * 1e-9);
    munmap(d, mapped(n));
    LOG("%s: %s", rom, msg);
    return (*e)->NewStringUTF(e, msg);
}

static char game_code[8], look[600];
static void picture(const char *t);
/* Starts the game; null, or what went wrong. saveType may be empty. */
FN(jstring, start)(JNIEnv *e, jclass k, jstring jrom, jstring jpack, jstring jsave, jstring jtype, jstring jlearned, jstring jlog, jstring jabout) {
    char rom[512], path[512], save[512], type[32], log[512], err[200];
    if (g) return (*e)->NewStringUTF(e, "a game is already running");
    copy(e, jrom, rom, sizeof rom); copy(e, jpack, path, sizeof path); copy(e, jsave, save, sizeof save); copy(e, jtype, type, sizeof type);
    copy(e, jlearned, learned_path, sizeof learned_path); copy(e, jlog, log, sizeof log);
    if (log[0] && freopen(log, "w", stderr)) setvbuf(stderr, 0, _IOLBF, 0);
    char about[300];
    copy(e, jabout, about, sizeof about);
    fprintf(stderr, "%s\n", about);
    u32 n = 0;
    u8 *d = map_file(rom, &n);
    if (!d) return (*e)->NewStringUTF(e, "the ROM cannot be opened");
    if (pack_load(&pack, path, d, n, err, sizeof err)) { munmap(d, mapped(n)); return (*e)->NewStringUTF(e, err); }
    g = nds_create(d, n);
    nds_option(g, "--save", save);
    if (type[0]) nds_option(g, "--save-type", type);
    pack_attach(&pack, &g->arm9, &g->arm7);
    g->arm9.log_miss = g->arm7.log_miss = learn;
    crash_watch();
    nds_direct_boot(g, pack.arm9, pack.arm9_len);
    atomic_store(&running, 1);
    memcpy(game_code, d + 12, 4);
    hd_want_gl(1);
    hd_start(picture_ready);
    picture(look);
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 4 << 20);
    int bad = pthread_create(&machine_th, &at, machine, 0) || pthread_create(&present_th, 0, present, 0);
    pthread_attr_destroy(&at);
    return bad ? (*e)->NewStringUTF(e, "no thread for the game") : 0;
}

/* screen 0 is the top one, 1 the bottom; surface may be null */
FN(void, setSurface)(JNIEnv *e, jclass k, jint i, jobject surface) {
    ANativeWindow *w = surface ? ANativeWindow_fromSurface(e, surface) : 0;
    if (hd_gl_active()) {
        static ANativeWindow *was[2];
        if (w) ANativeWindow_setFrameRate(w, 59.8261f, ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_DEFAULT);
        hd_window(i & 1, w);                /* returns when the old one is out of use */
        if (was[i & 1]) ANativeWindow_release(was[i & 1]);
        was[i & 1] = w;
        return;
    }
    if (w) {
        ANativeWindow_setBuffersGeometry(w, SCREEN_W * SCALE, SCREEN_H * SCALE, WINDOW_FORMAT_RGBX_8888);
        ANativeWindow_setFrameRate(w, 59.8261f, ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_DEFAULT);
    }
    pthread_mutex_lock(&win_mu);            /* waits for a frame being drawn: the old surface may go after this returns */
    if (win[i & 1]) ANativeWindow_release(win[i & 1]);
    win[i & 1] = w;
    pthread_mutex_unlock(&win_mu);
    pthread_mutex_lock(&frame_mu); frame_no++; pthread_cond_signal(&frame_cv); pthread_mutex_unlock(&frame_mu);
}
FN(void, keys)(JNIEnv *e, jclass k, jint mask) { atomic_store(&in_keys, (u32)mask); }
FN(void, touch)(JNIEnv *e, jclass k, jboolean down, jint x, jint y) {
    x = x < 0 ? 0 : x > 255 ? 255 : x; y = y < 0 ? 0 : y > 191 ? 191 : y;
    atomic_store(&in_touch, (down ? 1u << 31 : 0) | (u32)x << 8 | (u32)y);
}
/* The picture, as lines of name=value (Remaster.java); what a line does not say is as the game's profile has it. */
static int yes(const char *t, const char *name, int or) { char k[40]; const char *p; snprintf(k, sizeof k, "\n%s=", name); p = strstr(t, k); return p ? strncmp(p + strlen(k), "no", 2) != 0 : or; }
static const char *value(const char *t, const char *name) { char k[40]; const char *p; snprintf(k, sizeof k, "\n%s=", name); p = strstr(t, k); return p ? p + strlen(k) : ""; }
static void picture(const char *t) {
    HdSettings s;
    memset(&s, 0, sizeof s);
    hd_profile(game_code, &s);
    s.scale = value(t, "size")[0] == '4' ? 4 : value(t, "size")[0] == '3' ? 3 : 2;
    s.textures = !strncmp(value(t, "textures"), "original", 8) ? HD_TEX_ORIGINAL : !strncmp(value(t, "textures"), "smooth", 6) ? HD_TEX_SMOOTH : HD_TEX_PAINTED;
    s.smooth2d = yes(t, "rounded2d", 0); s.shading = yes(t, "shading", 1); s.shadows = yes(t, "shadows", 1); s.round = yes(t, "round", 1); s.wide = yes(t, "wide", 1);
    float x, y, z;
    if (sscanf(value(t, "sun"), "%f,%f,%f", &x, &y, &z) == 3 && x * x + y * y + z * z > 0) { s.sun[0] = x; s.sun[1] = y; s.sun[2] = z; }
    if (sscanf(value(t, "shadow"), "%f", &x) == 1 && x >= 0 && x <= 1) s.strength = x;
    s.original = !strncmp(value(t, "picture"), "original", 8);
    hd_configure(hd_gl_active() || !s.original, &s);
}
FN(void, picture)(JNIEnv *e, jclass k, jstring jtext) { char t[590]; copy(e, jtext, t, sizeof t); snprintf(look, sizeof look, "\n%s", t); if (g) picture(look); }
/* whether the graphics chip draws: then a screen's view may have any shape */
FN(jboolean, graphicsChip)(JNIEnv *e, jclass k) { return hd_gl_active() != 0; }
FN(void, textureDir)(JNIEnv *e, jclass k, jstring jdir) { char dir[512]; copy(e, jdir, dir, sizeof dir); hd_set_dir(dir); }
FN(void, fastForward)(JNIEnv *e, jclass k, jboolean on) { atomic_store(&fast, on); }
FN(void, mute)(JNIEnv *e, jclass k, jboolean on) { atomic_store(&volume_off, on); }
/* Pausing waits until the machine stands still and the save is on disk (at most a second). */
FN(void, pause)(JNIEnv *e, jclass k, jboolean on) {
    atomic_store(&paused, on);
    for (int i = 0; on && i < 200 && g && atomic_load(&running) && !atomic_load(&parked); i++) usleep(5000);
}
FN(void, stop)(JNIEnv *e, jclass k) {
    if (!atomic_exchange(&running, 0)) return;
    pthread_mutex_lock(&frame_mu); pthread_cond_signal(&frame_cv); pthread_mutex_unlock(&frame_mu);
    pthread_join(machine_th, 0);
    pthread_join(present_th, 0);
    hd_stop();
}
/* frames per second, percent of the frame time used, instructions interpreted so far; or "!" when the game crashed */
FN(jstring, stats)(JNIEnv *e, jclass k) {
    char m[160];
    if (!g) return 0;
    if (g->arm9.stop || g->arm7.stop) snprintf(m, sizeof m, "!the game stopped at %08x (ARM%d)", g->arm9.stop ? g->arm9.r[15] : g->arm7.r[15], g->arm9.stop ? 9 : 7);
    else {
        static u32 f0;
        static s64 t0;
        u32 f, ns, tex;
        s64 t = now_ns();
        hd_stats(&f, &ns, &tex);
        int n = snprintf(m, sizeof m, "%.1f fps, %.0f%% of a frame, %llu interpreted", atomic_load(&fps10) / 10.0, atomic_load(&load10) / 10.0,
                         (unsigned long long)(g->arm9.interp_insns + g->arm7.interp_insns));
        if (hd_on && t0) snprintf(m + n, sizeof m - (size_t)n, "\n%s: %.0f pictures a second, %u textures", hd_gl_active() ? "graphics chip" : "processor", (f - f0) * 1e9 / (double)(t - t0), tex);
        f0 = f; t0 = t;
    }
    return (*e)->NewStringUTF(e, m);
}
