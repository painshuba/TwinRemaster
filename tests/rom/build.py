"""Build the homebrew test ROM with clang: python3 tests/rom/build.py OUT_DIR
The program is dsnative's tests/hw (MIT); rt.c and rt.s stand in for libgcc."""
import glob, os, struct, subprocess, sys
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)
from nds import build_rom, blz_compress, Rom
out = sys.argv[1]; os.makedirs(out, exist_ok=True)
src = lambda f: os.path.join(HERE, f)
run = lambda *c: subprocess.run(c, check=True)
def link(cpu, target, mcpu, files):
    objs = []
    for f in files:
        o = os.path.join(out, f'{os.path.basename(f)}.{cpu}.o'); objs.append(o)
        run('clang', f'--target={target}', f'-mcpu={mcpu}', '-mthumb', '-O2', '-ffreestanding', '-fno-strict-aliasing', '-fno-builtin' if 'rt.c' in f or 'libc.c' in f else '-fno-exceptions', '-w', '-c', f, '-o', o)
    elf, b = os.path.join(out, f'arm{cpu}.elf'), os.path.join(out, f'arm{cpu}.bin')
    run('ld.lld', '-T', src(f'arm{cpu}.ld'), '-o', elf, *objs); run('llvm-objcopy', '-O', 'binary', '-R', '.bss', elf, b)
    return elf, open(b, 'rb').read()
e9, arm9 = link(9, 'armv5te-none-eabi', 'arm946e-s', [src(f) for f in ('crt0_9.s', 'main9.c', 'suite.c', 'libc.c', 'rt.c', 'rt.s')] + sorted(glob.glob(src('*_9.c'))))
e7, arm7 = link(7, 'armv4t-none-eabi', 'arm7tdmi', [src(f) for f in ('crt0_7.s', 'main7.c', 'libc.c', 'rt.c')] + sorted(glob.glob(src('*_7.c'))))
syms = {p[2]: int(p[0], 16) for p in (l.split() for l in subprocess.run(['llvm-nm', e9], check=True, capture_output=True, text=True).stdout.splitlines()) if len(p) == 3}
packed = bytearray(blz_compress(arm9, syms['_crt0_end'] - 0x02000000))
struct.pack_into('<I', packed, syms['_start_ModuleParams'] - 0x02000000 + 0x14, 0x02000000 + len(packed))
rom = build_rom(bytes(packed), 0x02000000, 0x02000000, arm7, 0x02380000, 0x02380000, title='DSNATIVETEST', gamecode='DSNT', files={'hello.txt': b'Hello from the cartridge!\n'})
open(os.path.join(out, 'test.nds'), 'wb').write(rom); Rom.load(rom)
host = os.path.join(out, 'host_suite'); run('cc', '-O2', '-w', '-o', host, src('host.c'), src('suite.c'))
open(os.path.join(out, 'host_ref.txt'), 'w').write(subprocess.run([host], check=True, capture_output=True, text=True).stdout)
print(f'test.nds: ARM9 {len(arm9)} bytes ({len(packed)} compressed), ARM7 {len(arm7)} bytes')
