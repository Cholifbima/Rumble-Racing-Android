"""Inclusive share per marker (stack scan). for our own ps2EntryRunner, symbolised from its linker map. usage: python -I tools/sampler.py PID MAP SECONDS"""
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

import struct
k.ReadProcessMemory.argtypes = [W.HANDLE, C.c_void_p, C.c_void_p, C.c_size_t, C.c_void_p]
busy = None; c0 = {t: cpu(t) for t in th}; time.sleep(1); busy = sorted(th, key=lambda t: c0[t] - cpu(t))[int(sys.argv[4]) if len(sys.argv) > 4 else 0]; hh = th[busy]
leaf = collections.Counter(); inc = collections.Counter(); ex = collections.Counter(); N = 0; t0 = time.time()
size = {b: s for b, s, n in M}[exe]; lo, hi = exe, exe + size
buf = C.create_string_buffer(8192); n = C.c_size_t(); cache = {}
def s2(a):
    if a not in cache: cache[a] = sym(a)
    return cache[a]
while time.time() - t0 < secs:
    k.SuspendThread(hh); C.memset(ctx, 0, 1232); C.c_uint.from_address(ctx + 0x30).value = 0x100003; k.GetThreadContext(hh, ctx)
    rip = C.c_ulonglong.from_address(ctx + 0xF8).value; rsp = C.c_ulonglong.from_address(ctx + 0x98).value
    k.ReadProcessMemory(h, rsp, buf, 8192, C.byref(n)); k.ResumeThread(hh); N += 1
    st = [s2(a) for a in struct.unpack('<1024Q', buf.raw) if lo <= a < hi]
    l = s2(rip); leaf[l] += 1
    if l.startswith('['): ex[l + ' <- ' + ' < '.join(x[:38] for x in st[:7])] += 1
    for x in set(st + [l]): inc[x] += 1
    time.sleep(.002)
print('N', N)
for nm, c in (('leaf', leaf), ('ext', ex), ('incl', inc)):
    print('==', nm); [print('%5.1f%% %s' % (v * 100 / N, x[:120])) for x, v in c.most_common({'leaf': 70, 'ext': 14, 'incl': 60}[nm])]
