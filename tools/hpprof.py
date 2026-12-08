"""Summarise the phone's in-app profile. usage: python -I tools/hpprof.py FILE [ROWS]   (game started with PS2_PROF=DELAY,SECONDS,FILE)"""
import sys, struct, subprocess, bisect, collections, os
R = os.path.dirname(os.path.dirname(os.path.abspath(__file__))); N = r'D:/AndroidSDK/SDK/ndk/28.2.13676358/toolchains/llvm/prebuilt/windows-x86_64/bin/'
d = open(sys.argv[1], 'rb').read(); base = struct.unpack_from('<Q', d)[0]; rows = int(sys.argv[2]) if len(sys.argv) > 2 else 25
sy = []
for l in subprocess.run([N + 'llvm-nm.exe', '-C', '-n', '--defined-only', os.path.join(R, 'toolchain/b-android/ps2xRuntime/libps2EntryRunner.so')], capture_output=True, text=True, errors='replace').stdout.splitlines():
    p = l.split(' ', 2)
    if len(p) == 3 and p[1] in 'tTwW': sy.append((int(p[0], 16), p[2]))
ad = [a for a, _ in sy]; T = collections.defaultdict(collections.Counter)
def name(pc):
    if base <= pc < base + ad[-1] + 65536: return sy[bisect.bisect(ad, pc - base) - 1][1][:110]
for i in range(8, len(d) - 23, 24):
    pc, lr, tid = struct.unpack_from('<QQI', d, i); T[tid][name(pc) or '[lib] <- ' + (name(lr) or '?')] += 1
for tid, c in sorted(T.items(), key=lambda x: -sum(x[1].values()))[:5]:
    t = sum(c.values()); print('--- tid', tid, t, 'samples'); [print('%5.1f%%  %s' % (100 * k / t, n)) for n, k in c.most_common(rows)]
