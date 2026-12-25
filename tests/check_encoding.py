"""Decode generated code with the simulator's field rules, assemble the text with LLVM and compare
the bytes: both must mean the same instruction. python3 tests/check_encoding.py code.bin"""
import re, subprocess, sys, tempfile, os
CC = 'eq ne hs lo mi pl vs vc hi ls ge lt gt le al nv'.split()
def sx(v, b): return v - (1 << b) if v >> (b - 1) & 1 else v
def dis(w, a):
    f = lambda hi, lo: w >> lo & ((1 << hi - lo + 1) - 1)
    d, n, m, sf = f(4, 0), f(9, 5), f(20, 16), f(31, 31)
    r = lambda k, x=sf: ('xzr' if x else 'wzr') if k == 31 else ('x' if x else 'w') + str(k)
    sp = lambda k, x=sf: ('sp' if x else 'wsp') if k == 31 else r(k, x)
    sh = lambda: '' if not f(15, 10) and not f(23, 22) else f', {["lsl", "lsr", "asr", "ror"][f(23, 22)]} #{f(15, 10)}'
    if w & 0x1F800000 == 0x12800000:
        o = {0: 'movn', 2: 'movz', 3: 'movk'}[f(30, 29)]
        return f'{o} {r(d)}, #{f(20, 5)}' + (f', lsl #{16 * f(22, 21)}' if f(22, 21) else '')
    if w & 0x1F800000 == 0x11000000:
        o = ['add', 'adds', 'sub', 'subs'][f(30, 29)]
        return f'{o} {(r if f(29, 29) else sp)(d)}, {sp(n)}, #{f(21, 10)}' + (', lsl #12' if f(22, 22) else '')
    if w & 0x1F200000 == 0x0B000000: return f'{["add", "adds", "sub", "subs"][f(30, 29)]} {r(d)}, {r(n)}, {r(m)}{sh()}'
    if w & 0x1F000000 == 0x0A000000:
        return f'{[["and", "orr", "eor", "ands"], ["bic", "orn", "eon", "bics"]][f(21, 21)][f(30, 29)]} {r(d)}, {r(n)}, {r(m)}{sh()}'
    if w & 0x9F800000 == 0x12000000:
        v = (1 << f(15, 10) + 1) - 1; k = f(21, 16); v = (v >> k | v << 32 - k) & 0xFFFFFFFF
        return f'{["and", "orr", "eor", "ands"][f(30, 29)]} {sp(d)}, {r(n)}, #{v}'
    if w & 0x1FE0FC00 == 0x1A000000: return f'{["adc", "adcs", "sbc", "sbcs"][f(30, 29)]} {r(d)}, {r(n)}, {r(m)}'
    if w & 0x1F800000 == 0x13000000: return f'{["sbfm", "", "ubfm"][f(30, 29)]} {r(d)}, {r(n)}, #{f(21, 16)}, #{f(15, 10)}'
    if w & 0xFFE08000 == 0x13800000: return f'extr {r(d)}, {r(n)}, {r(m)}, #{f(15, 10)}'
    if w & 0x7FE0F000 == 0x1AC02000: return f'{["lsl", "lsr", "asr", "ror"][f(11, 10)]}v {r(d)}, {r(n)}, {r(m)}'
    if w & 0xFFFFFC00 == 0x5AC01000: return f'clz {r(d)}, {r(n)}'
    if w & 0xFFE00C00 == 0x1A800400: return f'csinc {r(d)}, {r(n)}, {r(m)}, {CC[f(15, 12)]}'
    if w & 0xFFE08000 == 0x1B000000: return f'madd {r(d)}, {r(n)}, {r(m)}, {r(f(14, 10))}'
    if w & 0xFF608000 == 0x9B200000: return f'{"u" if f(23, 23) else "s"}maddl {r(d)}, {r(n, 0)}, {r(m, 0)}, {r(f(14, 10))}'
    if w & 0xBF800000 == 0xB9000000:
        x = f(30, 30); o = f(21, 10) << (3 if x else 2)
        return f'{"ldr" if f(22, 22) else "str"} {r(d, x)}, [{sp(n, 1)}' + (f', #{o}]' if o else ']')
    if w & 0x3F20EC00 == 0x38206800:
        z, o = f(31, 30), f(23, 22)
        nm = {0: 'str', 1: 'ldr', 3: 'ldrs'}[o] + {0: 'b', 1: 'h', 2: '', 3: ''}[z]
        return f'{nm} {r(d, z == 3)}, [{sp(n, 1)}, {r(m, 1)}' + (f', lsl #{z}]' if f(12, 12) else ']')
    if w & 0x7C000000 == 0x28000000:
        o = sx(f(21, 15), 7) * (8 if sf else 4); nm = 'ldp' if f(22, 22) else 'stp'; p = f'{nm} {r(d)}, {r(f(14, 10))}, [{sp(n, 1)}'
        return p + (f'], #{o}' if f(25, 23) == 1 else f', #{o}]!' if f(25, 23) == 3 else f', #{o}]' if o else ']')
    if w & 0x7C000000 == 0x14000000: return f'{"bl" if sf else "b"} #{4 * sx(f(25, 0), 26)}'
    if w & 0xFF000010 == 0x54000000: return f'b.{CC[d]} #{4 * sx(f(23, 5), 19)}'
    if w & 0x7E000000 == 0x34000000: return f'{"cbnz" if f(24, 24) else "cbz"} {r(d)}, #{4 * sx(f(23, 5), 19)}'
    if w & 0x7E000000 == 0x36000000: return f'{"tbnz" if f(24, 24) else "tbz"} {r(d)}, #{sf << 5 | f(23, 19)}, #{4 * sx(f(18, 5), 14)}'
    if w & 0x9F000000 == 0x10000000: return f'adr {r(d, 1)}, #{sx(f(23, 5) << 2 | f(30, 29), 21)}'
    if w & 0xFFFFFC1F == 0xD61F0000: return f'br {r(n, 1)}'
    if w & 0xFFFFFC1F == 0xD63F0000: return f'blr {r(n, 1)}'
    if w == 0xD65F03C0: return 'ret'
    if w & 0xFFFFFFE0 == 0xD53B4200: return f'mrs {r(d, 1)}, nzcv'
    if w & 0xFFFFFFE0 == 0xD51B4200: return f'msr nzcv, {r(d, 1)}'
    if w == 0xD4200000: return 'brk #0'
    return '?'
code = open(sys.argv[1], 'rb').read()
words = sorted({code[i:i + 4] for i in range(0, len(code) - 3, 4)})
text = [dis(int.from_bytes(w, 'little'), 0) for w in words]
unknown = [w for w, x in zip(words, text) if x == '?']
if unknown:
    sys.exit(f'{len(unknown)} words are no instruction the simulator knows, first {unknown[0][::-1].hex()}')
with tempfile.TemporaryDirectory() as t:
    a, o, b = (os.path.join(t, x) for x in ('a.s', 'a.o', 'a.bin'))
    open(a, 'w').write('\n'.join(text) + '\n')
    subprocess.run(['llvm-mc', '-triple=aarch64', '-filetype=obj', a, '-o', o], check=True)
    subprocess.run(['llvm-objcopy', '-O', 'binary', '-j', '.text', o, b], check=True)
    got = open(b, 'rb').read()
bad = [(w, x, got[4 * i:4 * i + 4]) for i, (w, x) in enumerate(zip(words, text)) if got[4 * i:4 * i + 4] != w]
for w, x, g in bad[:12]:
    print(f'{w[::-1].hex()}  read as "{x}", which LLVM assembles to {g[::-1].hex()}')
print(f'{len(code) // 4} instructions, {len(words)} different ones, {len({x.split()[0] for x in text})} mnemonics: {len(bad)} disagreements with LLVM')
sys.exit(bool(bad))
