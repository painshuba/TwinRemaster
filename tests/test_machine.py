"""The whole machine: compile the homebrew test ROM, run it with the compiled code and again fully
interpreted, and compare what it prints with the host's own results and the expected hardware behaviour.
The checks are dsnative's tests/test_hw.py (MIT)."""
import glob, os, subprocess, sys
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__))); R = os.path.join(ROOT, 'build', 'rom'); H = os.path.join(ROOT, 'tests', 'rom')
args, extra = [], []
for p in sorted(glob.glob(os.path.join(H, 'expect_*.txt'))):
    for l in open(p).read().splitlines():
        if l.startswith('args:'): args += l[5:].split()
        elif l.strip() and not l.startswith('#'): extra.append(l)
def go(png, *more):
    for n in ('save.sav', 'save.sav.tmp', 'missing.txt'):
        if os.path.exists(os.path.join(R, n)): os.remove(os.path.join(R, n))
    r = subprocess.run([os.path.join(ROOT, 'build', 'headless'), 'test.nds', 'test.twp', '--frames', '100', '--png', png, '--keys', '35:E,45:ED,55:', '--stats', *more,
                        *[a.replace('../', '') for a in args]], cwd=R, capture_output=True, text=True)
    return r, {l.split()[0]: l for l in (x[8:] for x in r.stdout.splitlines() if x.startswith('[debug] ')) if l.split()}
subprocess.run([os.path.join(ROOT, 'build', 'compile'), 'test.nds', 'test.twp'], cwd=R, check=True)
res, got = go('screen.png'); print(res.stderr.strip())
bad = []
for l in open(os.path.join(R, 'host_ref.txt')).read().splitlines():
    if got.get(l.split()[0]) != l: bad.append(f'suite: expected "{l}", got "{got.get(l.split()[0])}"')
want = {'hwmath': 'hwmath ok 00000000', 'card': 'card Hello from the cartridge!', 'ipc': 'ipc 00000004 00000007 0000000a 0000000d 00000010', 'sprite': 'sprite 000000a0 0000006c', 'DONE': 'DONE'}
want |= {l.split()[0]: l for l in extra}
for k, v in want.items():
    if got.get(k) != v: bad.append(f'expected "{v}", got "{got.get(k)}"')
if not got.get('timer', '').startswith('timer ok'): bad.append(f'timer: {got.get("timer")}')
ires, igot = go('screen_interp.png', '--interp-only')
for k in sorted(set(got) | set(igot)):
    if k != 'timer' and got.get(k) != igot.get(k): bad.append(f'compiled "{got.get(k)}", interpreted "{igot.get(k)}"')
hd, hgot = go('screen_hd.png', '--hd-check', '1'); print([l for l in hd.stderr.splitlines() if l.startswith('hd:')])
if hd.returncode: bad.append('the remastered picture of 2D screens is not the same')
if {k: v for k, v in hgot.items() if k != 'timer'} != {k: v for k, v in got.items() if k != 'timer'}: bad.append('the game notices the remastered picture')
# the top screen is a still picture; the bottom one scrolls with time, which interpreted code spends differently
from PIL import Image
top = [Image.open(os.path.join(R, n)).convert('RGB').crop((0, 0, 256, 192)).tobytes() for n in ('screen.png', 'screen_interp.png')]
if top[0] != top[1]: bad.append('the top screens differ')
# what the first run missed is learned: compiled from the list, nothing is left to interpret
go('screen.png')
subprocess.run([os.path.join(ROOT, 'build', 'compile'), 'test.nds', 'test.twp', 'missing.txt'], cwd=R, check=True)
learned, _ = go('screen.png', '--no-interp'); print(learned.stderr.strip().splitlines()[1])
if 'ARM9 0 instructions' not in learned.stderr or 'ARM7 0 instructions' not in learned.stderr or learned.returncode: bad.append('code was still interpreted after learning')
print('\n'.join(['FAILED'] + bad) if bad else f'ok: {len(got)} results match the host, the expected hardware and the interpreter; nothing left to interpret after one learning run'); sys.exit(bool(bad))
