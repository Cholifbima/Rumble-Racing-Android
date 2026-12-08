"""Dump rough call stacks of every thread. (from sampler.py) for our own ps2EntryRunner, symbolised from its linker map. usage: python -I tools/sampler.py PID MAP SECONDS"""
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

k.ReadProcessMemory.argtypes = [W.HANDLE, C.c_void_p, C.c_void_p, C.c_size_t, C.c_void_p]; h2 = k.OpenProcess(0x410, False, pid)
import struct
for t, hh in th.items():
    if k.SuspendThread(hh) == 0xffffffff: continue
    C.memset(ctx, 0, 1232); C.c_uint.from_address(ctx + 0x30).value = 0x100003
    g = k.GetThreadContext(hh, ctx); rip = C.c_ulonglong.from_address(ctx + 0xF8).value; rsp = C.c_ulonglong.from_address(ctx + 0x98).value
    buf = C.create_string_buffer(6144); n = C.c_size_t(); k.ReadProcessMemory(h2, rsp, buf, 6144, C.byref(n)); k.ResumeThread(hh)
    out = [sym(rip)] + [sym(a) for a in struct.unpack('<%dQ' % (n.value // 8), buf.raw[:n.value // 8 * 8]) if a > 0x10000]
    out = [x for x in out if x != '[?]' and not x.startswith('__imp')]; o = []
    [o.append(x) for x in out if not o or o[-1] != x]
    print('T', t, 'cpu', cpu(t) // 10000, 'ms', ' < '.join(x[:60] for x in o[:16]))
