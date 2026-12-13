"""Where the PC build spends its time: samples a running ps2EntryRunner.exe from outside and names the functions from its .map.
usage: python -I tools/pcprof.py PID SECONDS [TOP]   (Windows; threads with little work are left out)"""
import bisect, collections, ctypes as C, ctypes.wintypes as W, os, re, sys, time
pid, secs, top = int(sys.argv[1]), float(sys.argv[2]), int(sys.argv[3]) if len(sys.argv) > 3 else 25
k = C.WinDLL('kernel32', use_last_error=True); ps = C.WinDLL('psapi')
k.OpenThread.restype = k.OpenProcess.restype = k.CreateToolhelp32Snapshot.restype = W.HANDLE
k.SuspendThread.argtypes = k.ResumeThread.argtypes = [W.HANDLE]; k.GetThreadContext.argtypes = [W.HANDLE, C.c_void_p]
k.Thread32First.argtypes = k.Thread32Next.argtypes = [W.HANDLE, C.c_void_p]; ps.EnumProcessModules.argtypes = [W.HANDLE, C.c_void_p, W.DWORD, C.c_void_p]
ps.GetModuleFileNameExW.argtypes = [W.HANDLE, W.HMODULE, W.LPWSTR, W.DWORD]
class TE(C.Structure): _fields_ = [(n, W.DWORD) for n in ('size', 'usage', 'tid', 'pid', 'pri', 'delta', 'flags')]
proc = k.OpenProcess(0x410, False, pid); mods = (W.HMODULE * 4)(); need = W.DWORD()
ps.EnumProcessModules(proc, mods, C.sizeof(mods), C.byref(need)); base = mods[0]
name = C.create_unicode_buffer(600); ps.GetModuleFileNameExW(proc, mods[0], name, 600)
syms = []; pref = 0
for l in open(os.path.splitext(name.value)[0] + '.map', errors='replace'):
    if 'Preferred load address' in l: pref = int(l.split()[-1], 16)
    m = re.match(r'\s*000[1-9]:[0-9a-f]+\s+(\S+)\s+([0-9a-f]{16}) f', l)
    if m: syms.append((int(m[2], 16) - pref, m[1]))
syms.sort(); keys = [s[0] for s in syms]; end = keys[-1] + 65536
snap = k.CreateToolhelp32Snapshot(4, 0); te = TE(); te.size = C.sizeof(te); tids = []; ok = k.Thread32First(snap, C.byref(te))
while ok:
    if te.pid == pid: tids.append(te.tid)
    ok = k.Thread32Next(snap, C.byref(te))
hs = {t: k.OpenThread(0x4A, False, t) for t in tids}
raw = C.create_string_buffer(1232 + 16); ctx = (C.addressof(raw) + 15) & ~15
hit = collections.defaultdict(collections.Counter); until = time.time() + secs; n = 0
def cpu(h):
    a = [C.c_ulonglong() for _ in range(4)]; k.GetThreadTimes(W.HANDLE(h), *[C.byref(x) for x in a]); return (a[2].value + a[3].value) / 1e7
t0 = {t: cpu(h) for t, h in hs.items()}; began = time.time()
while time.time() < until:
    for t, h in hs.items():
        if k.SuspendThread(h) == 0xffffffff: continue
        C.memset(ctx, 0, 1232); C.cast(ctx + 48, C.POINTER(W.DWORD))[0] = 0x100001; good = k.GetThreadContext(h, ctx)
        rip = C.cast(ctx + 248, C.POINTER(C.c_ulonglong))[0] if good else 0; k.ResumeThread(h)
        if rip: hit[t][syms[bisect.bisect(keys, rip - base) - 1][1] if base + keys[0] <= rip < base + end else 'outside the game'] += 1
    n += 1; time.sleep(0.001)
for t in sorted(hit, key=lambda t: cpu(hs[t]) - t0[t], reverse=True)[:4]:
    print('thread', t, '%.0f%% of a core' % (100 * (cpu(hs[t]) - t0[t]) / (time.time() - began)), 'samples', n)
    for s, c in hit[t].most_common(top): print('  %5.1f%%' % (100 * c / n), re.sub(r'@@.*', '', s)[:110])
