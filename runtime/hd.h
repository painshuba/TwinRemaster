/* The remastered picture: the DS's own frame drawn again, 2 or 4 times as large each way, with filtered textures.
 *
 * The machine is not changed by it. gpu3d_render.c and gpu2d.c still make the DS's picture, which games can read
 * back (display capture), and beside that they note down what a frame is made of: the polygon list, and for each 2D
 * pixel its two front-most layers. A thread of its own draws the large picture from those notes. When it is slower
 * than the game it leaves frames out; the game's speed does not depend on it. */
#ifndef HD_H
#define HD_H
#include "gpu3d.h"

struct Nds;

/* what a DS pixel shows besides the 3D layer */
typedef struct {
    u16 c1, c2;                 /* the front-most 2D layer and the one behind it, 15-bit */
    u8 id1, id2;                /* 0-3 a background, 4 a sprite, 5 the backdrop */
    u8 pos3d;                   /* how many of the two are in front of the 3D layer; 3: no 3D here */
    u8 fl;
} HdRec;
/* HdRec.fl; bits 4-7 are a bitmap sprite's own alpha, less one */
enum { HD_FX = 1, HD_SOLID3D = 2, HD_SEMI = 4, HD_OBJALPHA = 8 };

typedef struct {
    u16 bldcnt, hofs;           /* BLDCNT; BG0HOFS, which moves the 3D layer */
    u8 is3d, effect, eva, evb, ey, mb, mf;      /* mb, mf: master brightness, mode and factor */
    u8 screen;                  /* 0 top, 1 bottom */
} HdLine;

enum { HD_TEX_ORIGINAL, HD_TEX_SMOOTH, HD_TEX_PAINTED };
typedef struct {
    int scale;                  /* 2 or 4 times the DS's size; with the graphics chip 2, 3 or 4: the screen's own resolution, 1.5 or 2 times that */
    int textures;               /* HD_TEX_* */
    int smooth2d;               /* round off the steps in sprites, backgrounds and text */
    /* the graphics chip only: */
    int shading;                /* contact shading and a light edge */
    int shadows;                /* cast by a sun */
    int round;                  /* curved models */
    int wide;                   /* 3D fills a screen wider than the DS's */
    int original;               /* the DS's own picture, shown the same way */
    /* what a game's profile sets (hd_profile) */
    float sun[3];               /* towards the sun, as the camera sees it: right, up, towards the viewer */
    float crease;               /* the cosine of the sharpest bend that is still smoothed */
    float strength;             /* of the shadows, 0..1 */
    int blobs;                  /* the game's own shadows are white textures in a dark colour: left out under a sun */
    float roll[3];              /* the ground is wrapped round a cylinder: roughly its axis (height, towards the viewer) and its radius as the camera sees them; radius 0: it is flat */
    float tile[2];              /* the size of the ground's blocks, across and along: where one is tells how far the camera has moved */
    int indoors;                /* a black background means indoors: no sun there */
} HdSettings;

extern int hd_on;               /* read by the machine's thread; changed only through hd_apply, between frames */

/* Settings with a game's own (by the first three letters of its code) filled in: the rest is as it was. */
void hd_profile(const char *code, HdSettings *set);
/* Asks for a change; any thread. on 0 is the DS's own picture. dir (may be 0) is where textures are kept as PNG. */
void hd_configure(int on, const HdSettings *set);
void hd_set_dir(const char *dir);
/* Between frames, on the machine's thread: takes what hd_configure asked for. */
void hd_apply(void);
/* Called on the drawing thread when a picture is ready; and stops everything (the machine must have stopped). */
void hd_start(void (*ready)(void));
/* Before hd_start: draw with the graphics chip if there is one that can. After it: whether it does. */
void hd_want_gl(int want);
int hd_gl_active(void);
/* With the graphics chip: the window (an ANativeWindow) a screen is shown in, or 0. Returns when the old one is no longer used. */
void hd_window(int screen, void *window);
/* Tests: the picture of a screen at w x h, bottom row last, R G B A bytes. */
int hd_grab(int screen, int w, int h, u32 *px);
void hd_stop(void);
/* The newest picture, R G B X bytes, held until hd_release; 0 when there is none (then show the DS's own). */
const u32 *hd_acquire(int screen, int *scale);
void hd_release(void);
/* Waits until everything handed over is drawn (tests). */
void hd_wait(void);
/* pictures drawn, and nanoseconds the last one took; textures remastered so far */
void hd_stats(u32 *frames, u32 *ns, u32 *textures);

/* for gpu2d.c, gpu3d_render.c and nds.c */
HdRec *hd_line(int engine, int line);
HdLine *hd_line_info(int engine, int line);
void hd_capture3d(struct Nds *s, const G3dList *L, const u64 *order, u32 nop);
void hd_submit(struct Nds *s);
/* gpu3d.c: a polygon as sent, before it is culled or cut to the screen; hidden: it faces away and is not drawn */
void hd_polygon(struct Nds *s, G3dClipVtx *const *v, int n, int hidden);
void hd_swap(struct Nds *s);         /* the list being filled is complete */
#endif
