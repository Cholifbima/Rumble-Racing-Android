"""Function/global/string inventory of the stripped EE ELF. usage: python -I tools/analyze.py ELF OUTDIR
Heuristic: starts come from jal targets and code following a completed function."""
import sys, os, struct, csv, collections, re
elf, out = sys.argv[1:3]
d = open(elf, 'rb').read(); B = 0x100000; img = d[0x100:0x100 + 0xeef80]; END = B + len(img); BSS_END = 0x24b000; GP = 0x1f16f0
W = struct.unpack('<%dI' % (len(img) // 4), img); w = lambda a: W[(a - B) >> 2]
jals = {(x & 0x3ffffff) << 2 for x in W if x >> 26 == 3}
T0 = 0x100008; lastjr = max(B + i * 4 for i, x in enumerate(W) if x == 0x03e00008); T1 = lastjr + 8
jals = {x for x in jals if T0 <= x < T1 + 64}; T1 = max(T1, max(jals) + 8)
# jump tables
def table(a):
    """address materialised for the table used by jr at a"""
    regs = {}
    for x in range(max(T0, a - 48), a, 4):
        i = w(x); op, rs, rt, im = i >> 26, i >> 21 & 31, i >> 16 & 31, i & 0xffff; s = im - 65536 if im & 0x8000 else im
        if op == 15: regs[rt] = im << 16
        elif op == 9 and rs in regs: regs[rt] = regs[rs] + s & 0xffffffff
    for v in regs.values():
        if T1 <= v < END and v % 4 == 0:
            t = []
            while v < END and T0 <= w(v) < T1 and w(v) % 4 == 0 and abs(w(v) - a) < 0x8000: t.append(w(v)); v += 4
            if len(t) > 1: return t
    return []
funcs = []; a = T0; njt = 0
starts = sorted(jals | {T0})
while a < T1:
    if w(a) == 0: a += 4; continue
    s = a; far = a; nxt = next((x for x in starts if x > s), T1)
    while a < nxt:
        i = w(a); op, rs, rt, fn = i >> 26, i >> 21 & 31, i >> 16 & 31, i & 63
        if op in (1, 4, 5, 6, 7, 20, 21, 22, 23) or (op in (16, 17, 18) and rs == 8):
            o = i & 0xffff; t = a + 4 + ((o - 65536 if o & 0x8000 else o) << 2)
            if t < nxt: far = max(far, t)
        if op == 0 and fn == 8 and rs != 31:
            t = table(a); njt += bool(t)
            far = max([far] + [x for x in t if x < nxt])
        end = (op == 0 and fn == 8 and rs == 31) or (op == 2) or (op == 4 and rs == rt == 0) or (op == 16 and i == 0x42000018)
        a += 4
        if end and a > far: a = min(a + 4, nxt) if op != 16 else a; break
    funcs.append((s, a))
SYS = {2:'SetGsCrt',4:'Exit',6:'LoadExecPS2',7:'ExecPS2',16:'AddIntcHandler',17:'RemoveIntcHandler',18:'AddDmacHandler',19:'RemoveDmacHandler',20:'EnableIntc',21:'DisableIntc',22:'EnableDmac',23:'DisableDmac',32:'CreateThread',33:'DeleteThread',34:'StartThread',35:'ExitThread',36:'ExitDeleteThread',37:'TerminateThread',41:'ChangeThreadPriority',43:'RotateThreadReadyQueue',47:'GetThreadId',48:'ReferThreadStatus',50:'SleepThread',51:'WakeupThread',60:'SetupThread',61:'SetupHeap',62:'EndOfHeap',64:'CreateSema',65:'DeleteSema',66:'SignalSema',68:'WaitSema',69:'PollSema',71:'ReferSemaStatus',100:'FlushCache',112:'GsGetIMR',113:'GsPutIMR',115:'SetVSyncFlag',118:'SifDmaStat',119:'SifSetDma',120:'SifSetDChain',121:'SifSetReg',122:'SifGetReg'}
def hw(v):
    for lo, hi, n in ((0x10000000,0x10002000,'TIMER'),(0x10002000,0x10003000,'IPU'),(0x10003000,0x10003800,'GIF'),(0x10003800,0x10003c00,'VIF0'),(0x10003c00,0x10004000,'VIF1'),(0x10004000,0x10008000,'FIFO'),(0x10008000,0x1000f000,'DMAC'),(0x1000f000,0x10010000,'INTC/SIF'),(0x11000000,0x11010000,'VUMEM'),(0x12000000,0x12002000,'GSREG'),(0x70000000,0x70004000,'SPR')):
        if lo <= v < hi: return n
glob = collections.defaultdict(lambda: [0, 0, 0, set()]); calls = {}; callers = collections.Counter(); info = []
sidx = {s for s, _ in funcs}
def cstr(v):
    if T1 <= v < END:
        m = re.match(rb'[\x20-\x7e\n]{4,}\x00', img[v - B:v - B + 400])
        if m and (v == T1 or img[v - B - 1] in (0, 10) or img[v-B-1] < 32): return m.group()[:-1].decode()
strs = {}
for s, e in funcs:
    regs = {28: GP}; tag = collections.Counter(); hws = set(); ss = []; cl = set(); sysn = set(); v1 = None
    for a in range(s, e, 4):
        i = w(a); op, rs, rt, rd, im = i >> 26, i >> 21 & 31, i >> 16 & 31, i >> 11 & 31, i & 0xffff; sim = im - 65536 if im & 0x8000 else im
        kind = None; v = None
        if op == 15: regs[rt] = im << 16; continue
        if op in (9, 13, 25):
            if op == 9 and rs == 0 and rt == 3: v1 = sim
            if rs in regs: v = (regs[rs] + sim if op != 13 else regs[rs] | im) & 0xffffffff; regs[rt] = v if rt != 28 else GP; kind = 'addr'
            elif rt != 28: regs.pop(rt, None)
        elif op in (32,33,35,36,37,39,49,54,55,30): 
            if rs in regs: v = (regs[rs] + sim) & 0xffffffff; kind = 'r'
            if op not in (49, 54) and rt != 28: regs.pop(rt, None)
        elif op in (40,41,43,57,62,63,31):
            if rs in regs: v = (regs[rs] + sim) & 0xffffffff; kind = 'w'
        elif op in (0, 28):
            if op == 28: tag['mmi'] += 1
            if op == 0 and i & 63 == 12 and v1 is not None: sysn.add(SYS.get(abs(v1), 'sys%d' % v1))
            if rd != 28: regs.pop(rd, None)
        elif op in (2, 3):
            t = (i & 0x3ffffff) << 2
            if t in sidx: cl.add(t) if op == 3 or not s <= t < e else 0
        if op == 17: tag['fpu'] += 1
        if op in (18, 54, 62): tag['vu0'] += 1
        if v is not None:
            h = hw(v & 0xdfffffff if v >> 28 in (2,3,10,11) else v)
            if h: hws.add(h)
            c = cstr(v) if kind == 'addr' else None
            if c: ss.append(c); strs.setdefault(v, (c, []))[1].append(s)
            elif T1 <= v < BSS_END and not c:
                g = glob[v]; g[{'r': 0, 'w': 1, 'addr': 2}[kind]] += 1; g[3].add(s)
        if a > s and w(a - 4) >> 26 == 3:
            for x in (2,3,4,5,6,7,8,9,10,11,12,13,14,15,24,25): regs.pop(x, None)
    calls[s] = cl
    for c in cl: callers[c] += 1
    info.append((s, e, tag, hws, ss, sysn))
def wr(n, h, rows):
    with open(os.path.join(out, n), 'w', newline='', encoding='utf-8') as f: x = csv.writer(f); x.writerow(h); x.writerows(rows)
def load(n):
    p = os.path.join(out, n)
    return list(csv.DictReader(open(p, encoding='utf-8'))) if os.path.exists(p) else []
MOD = load('modules.csv'); NAM = {int(r['addr'], 16): r for r in load('names.csv')}  # hand-edited, never overwritten
F = []
for s, e, tag, hws, ss, sysn in info:
    n = (e - s) // 4
    name = ('sys_' + sorted(sysn)[0]) if len(sysn) == 1 and n <= 8 else ''
    cat = 'sdk' if name else 'ipu' if 'IPU' in hws else 'hw' if hws - {'SPR'} else 'vu0math' if tag['vu0'] else 'simd' if tag['mmi'] > 2 else 'float' if tag['fpu'] else 'int'
    m = next((r for r in MOD if int(r['start'], 16) <= s < int(r['end'], 16)), {}); nm = NAM.get(s, {})
    F.append((f'0x{s:08x}', e - s, nm.get('name') or name, cat, callers[s], len(calls[s]), tag['fpu'], tag['vu0'], tag['mmi'], ' '.join(sorted(hws)), ' '.join(sorted(sysn)), ' | '.join(dict.fromkeys(x.strip()[:50] for x in ss))[:160], m.get('module', '?'), m.get('goal', '?'), m.get('plan', '?'), nm.get('status') or 'todo'))
wr('functions.csv', 'addr size name class callers callees fpu vu0 mmi hw syscalls strings module goal plan status'.split(), F)
wr('calls.csv', ('caller', 'callee'), [(f'0x{s:08x}', f'0x{c:08x}') for s in calls for c in sorted(calls[s])])
wr('globals.csv', 'addr region reads writes addr_taken funcs first_users name'.split(), [(f'0x{v:08x}', 'bss' if v >= END else 'data', *g[:3], len(g[3]), ' '.join(f'{x:x}' for x in sorted(g[3])[:4]), '') for v, g in sorted(glob.items())])
wr('strings.csv', ('addr', 'text', 'users'), [(f'0x{v:08x}', t, ' '.join(f'{x:x}' for x in sorted(set(u)))) for v, (t, u) in sorted(strs.items())])
print('text', hex(T0), hex(T1), 'funcs', len(funcs), 'bytes', sum(e - s for s, e in funcs), 'jumptables', njt, 'calls', sum(map(len, calls.values())), 'globals', len(glob), 'strings', len(strs))
print('class', collections.Counter(x[3] for x in F), 'not-jal starts', len(sidx - jals))
g = collections.defaultdict(lambda: [0, 0, 0])
for x in F: r = g[x[13], x[12], x[14]]; r[0] += 1; r[1] += x[1]; r[2] += x[15] != 'todo'
for k, v in sorted(g.items()): print(*k, *v)
