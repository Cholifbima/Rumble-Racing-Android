"""What became of the PS2 libraries inside the game's program. usage: python -I tools/sdkmap.py ELF RUNNER_DIR OUT.csv
Every function of the library blocks gets one state:
  ours        its whole job is done by our runtime (the generated file only calls ps2_stubs:: or ps2_syscalls::)
  not_needed  only reached through functions that are "ours", so it no longer runs
  translated  the original code, compiled for the phone ahead of time, and the game can still reach it
  unused      linked into the game, but nothing in the game leads to it
Found by following calls, jumps and addresses taken in the program from its entry. A table of functions counts
for whoever takes the address just before it. Names of blocks and their borders: re/modules.csv."""
import bisect, collections, csv, os, re, struct, sys
ELF, RUN, OUT = sys.argv[1:4]; ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
b = open(ELF, 'rb').read(); entry, phoff = struct.unpack_from('<II', b, 24); phes, phn = struct.unpack_from('<HH', b, 42); seg = []
for i in range(phn):
    t, off, va, _, fs, ms, *_ = struct.unpack_from('<8I', b, phoff + i * phes)
    if t == 1 and fs: seg.append((va, off, fs))
def word(a):
    for va, off, n in seg:
        if va <= a < va + n - 3: return struct.unpack_from('<I', b, off + a - va)[0]
rows = list(csv.DictReader(open(os.path.join(ROOT, 're/functions.csv'), encoding='utf-8')))
size = {int(r['addr'], 16): int(r['size']) for r in rows}; mod = {int(r['addr'], 16): r['module'] for r in rows}; name = {int(r['addr'], 16): r['name'] for r in rows}
for r in csv.DictReader(open(os.path.join(ROOT, 're/names.csv'), encoding='utf-8')): name[int(r['addr'], 16)] = r['name']
starts = sorted(size); GP = 0x1f16f0; TEXT = (0x100008, 0x1d7bb8)
def owner(a):
    i = bisect.bisect_right(starts, a) - 1; return starts[i] if i >= 0 and a < starts[i] + size[starts[i]] else None
calls = collections.defaultdict(set); taken = collections.defaultdict(set)
for f in starts:
    hi = {}; last = 0
    for a in range(f, f + size[f], 4):
        w = word(a); op, rs, rt, imm = w >> 26, w >> 21 & 31, w >> 16 & 31, w & 0xffff; s = imm - 65536 if imm > 32767 else imm
        if op in (2, 3):
            g = owner((w & 0x3ffffff) << 2)
            if g and g != f: calls[f].add(g)
        elif op in (1, 4, 5, 6, 7, 20, 21, 22, 23):
            g = owner(a + 4 + s * 4)
            if g and g != f: calls[f].add(g)
        if op == 15: hi[rt] = imm << 16
        elif op in (9, 13) or 32 <= op <= 63:
            v = GP + s if rs == 28 else (hi[rs] + s if op != 13 else hi[rs] | imm) if rs in hi else None
            if v is not None:
                taken[f].add(v & 0xffffffff)
                if v in size: calls[f].add(v)
            if op in (9, 13) and rt != rs: hi.pop(rt, None)
    # no return or jump at the end: it runs on into the next one
    end = f + size[f]; tail = [word(end - 8), word(end - 4)]
    if end in size and not any(t is not None and (t == 0x03e00008 or t >> 26 == 2 or (t >> 16 == 0x1000) or (t & 0xfc00003f) == 8 or t == 0x0c) for t in tail + [word(end - 12)]): calls[f].add(end)
who = collections.defaultdict(set)
for f, vs in taken.items():
    for v in vs:
        if v >= TEXT[1]: who[v].add(f)
marks = sorted(who); tables = 0
for va, off, n in seg:
    for a in range(max(va, TEXT[1] + 3 & ~3), va + n - 3, 4):
        g = word(a)
        if g in size:
            i = bisect.bisect_right(marks, a) - 1; tables += 1
            for f in who[marks[i]] if i >= 0 else (): calls[f].add(g)
            if i < 0: calls[0].add(g)
ours, have = {}, set()
for f in os.listdir(RUN):
    m = re.search(r'_0x([0-9a-f]+)\.cpp$', f)
    if m:
        have.add(int(m[1], 16)); s = open(os.path.join(RUN, f), encoding='utf-8', errors='ignore').read(3000); h = re.search(r'ps2_(?:stubs|syscalls)::(\w+)\(', s)
        if h and len(s) < 1000: ours[int(m[1], 16)] = h[1]
def reach(stop):
    seen, todo = set(), [entry, 0]
    while todo:
        f = todo.pop()
        if f in seen: continue
        seen.add(f)
        if f not in stop: todo += calls[f] - seen
    return seen
now, before = reach(ours), reach({})
out = []
for f in starts:
    if not (mod[f].startswith('sdk-') or f in ours): continue
    st = 'unused' if f not in before else 'ours' if f in ours and f in now else 'not_needed' if f not in now else 'translated'
    if st == 'translated' and f not in have and owner(f) == f:
        print('translated without a file of its own (part of the one before it):', hex(f), mod[f])
    out.append((f'0x{f:08x}', size[f], mod[f] if mod[f].startswith('sdk') else 'sdk-libgraph', name.get(f, ''), st, ours.get(f, '')))
with open(OUT, 'w', newline='\n', encoding='utf-8') as o: w = csv.writer(o, lineterminator='\n'); w.writerow(('addr', 'size', 'library', 'name', 'state', 'ours_is')); w.writerows(out)
t = collections.defaultdict(collections.Counter)
for r in out: t[r[2]][r[4]] += 1; t['all'][r[4]] += 1
for k, c in t.items(): print(f'{k:16}', sum(c.values()), dict(c))
game = [f for f in starts if f not in ours and not mod[f].startswith('sdk-') and mod[f] != 'crt0']; print('game', len(game), 'reached', sum(f in now for f in game), 'tables', tables, 'ours', len(ours), 'ours unreached', sum(f not in before for f in ours))
