"""Sampling CPU profiler for our own ps2EntryRunner, symbolised from its linker map. usage: python -I tools/sampler.py PID MAP SECONDS"""
import ctypes as C, ctypes.wintypes as W, sys, time, re, bisect, collections
pid, mp, secs = int(sys.argv[1]), sys.argv[2], float(sys.argv[3]); k = C.WinDLL('kernel32', use_last_error=True); ps = C.WinDLL('psapi')
for n, a, r in (('OpenProcess', [W.DWORD, W.BOOL, W.DWORD], W.HANDLE), ('OpenThread', [W.DWORD, W.BOOL, W.DWORD], W.HANDLE), ('SuspendThread', [W.HANDLE], W.DWORD), ('ResumeThread', [W.HANDLE], W.DWORD), ('GetThreadContext', [W.HANDLE, C.c_void_p], W.BOOL), ('CreateToolhelp32Snapshot', [W.DWORD, W.DWORD], W.HANDLE), ('GetThreadTimes', [W.HANDLE] + [C.c_void_p] * 4, W.BOOL)): f = getattr(k, n); f.argtypes = a; f.restype = r
h = k.OpenProcess(0x410, False, pid); mods = (C.c_void_p * 512)(); need = W.DWORD()
ps.EnumProcessModules.argtypes = [W.HANDLE, C.c_void_p, W.DWORD, C.c_void_p]; ps.EnumProcessModules(h, mods, C.sizeof(mods), C.byref(need))
class MI(C.Structure): _fields_ = [('b', C.c_void_p), ('s', W.DWORD), ('e', C.c_void_p)]
ps.GetModuleInformation.argtypes = [W.HANDLE, C.c_void_p, C.c_void_p, W.DWORD]; ps.GetModuleBaseNameW.argtypes = [W.HANDLE, C.c_void_p, W.LPWSTR, W.DWORD]
M = []
for m in mods[:need.value // 8]:
    i = MI(); ps.GetModuleInformation(h, m, C.byref(i), C.sizeof(i)); b = C.create_unicode_buffer(260); ps.GetModuleBaseNameW(h, m, b, 260); M.append((i.b, i.s, b.value))
exe = M[0][0]; T = open(mp, errors='replace').read(); pref = int(re.search(r'Preferred load address is ([0-9a-fA-F]+)', T).group(1), 16)
S = sorted((int(m.group(2), 16) - pref, m.group(1)) for m in re.finditer(r'^ 000[0-9]:[0-9a-f]{8}\s+(\S+)\s+([0-9a-f]{16})', T, re.M)); A = [x[0] for x in S]
def sym(rip):
    for b, s, n in M:
        if b <= rip < b + s:
            if b != exe: return '[' + n + ']'
            i = bisect.bisect_right(A, rip - b) - 1; return S[i][1][:110]
    return '[?]'
class TE(C.Structure): _fields_ = [('sz', W.DWORD), ('u', W.DWORD), ('tid', W.DWORD), ('pid', W.DWORD), ('x', C.c_long * 2), ('f', W.DWORD)]
sn = k.CreateToolhelp32Snapshot(4, 0); te = TE(); te.sz = C.sizeof(te); th = {}; ok = k.Thread32First(sn, C.byref(te))
while ok:
    if te.pid == pid: th[te.tid] = k.OpenThread(0x4A, False, te.tid)
    ok = k.Thread32Next(sn, C.byref(te))
raw = C.create_string_buffer(1232 + 16); ctx = (C.addressof(raw) + 15) & ~15
def cpu(t):
    v = [C.c_ulonglong() for _ in range(4)]; k.GetThreadTimes(th[t], *[C.byref(x) for x in v]); return v[2].value + v[3].value
t0 = time.time(); c0 = {t: cpu(t) for t in th}; R = {t: collections.Counter() for t in th}
while time.time() - t0 < secs:
    for t, hh in th.items():
        if k.SuspendThread(hh) == 0xffffffff: continue
        C.memset(ctx, 0, 1232); C.c_uint.from_address(ctx + 0x30).value = 0x100001
        g = k.GetThreadContext(hh, ctx); rip = C.c_ulonglong.from_address(ctx + 0xF8).value; k.ResumeThread(hh)
        if g: R[t][rip] += 1
    time.sleep(.003)
el = time.time() - t0
for t in sorted(th, key=lambda t: c0[t] - cpu(t)):
    u = (cpu(t) - c0[t]) / 1e7 / el * 100
    if u < 3: continue
    q = collections.Counter(); n = sum(R[t].values())
    for a, c in R[t].items(): q[sym(a)] += c
    print(f'--- thread {t} cpu {u:.0f}% samples {n}'); [print(f'{c * 100 / n:5.1f}% {s}') for s, c in q.most_common(22)]
