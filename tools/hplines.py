"""Where inside a function (name part) the phone profile lands, by inlined frame and by line. usage: hplines.py FILE NAME [ROWS]"""
import sys, struct, subprocess, bisect, collections, os
R = os.path.dirname(os.path.dirname(os.path.abspath(__file__))); N = r'D:/AndroidSDK/SDK/ndk/28.2.13676358/toolchains/llvm/prebuilt/windows-x86_64/bin/'
SO = os.path.join(R, 'toolchain/b-android/ps2xRuntime/libps2EntryRunner.so')
d = open(sys.argv[1], 'rb').read(); base = struct.unpack_from('<Q', d)[0]; rows = int(sys.argv[3]) if len(sys.argv) > 3 else 40
sy = []
for l in subprocess.run([N + 'llvm-nm.exe', '-C', '-n', '--defined-only', SO], capture_output=True, text=True, errors='replace').stdout.splitlines():
    p = l.split(' ', 2)
    if len(p) == 3 and p[1] in 'tTwW': sy.append((int(p[0], 16), p[2]))
ad = [a for a, _ in sy]; c = collections.Counter(); start = {}
for i in range(8, len(d) - 23, 24):
    pc = struct.unpack_from('<Q', d, i)[0] - base
    if 0 <= pc < ad[-1]:
        k = bisect.bisect(ad, pc) - 1
        if sys.argv[2] in sy[k][1]: c[pc] += 1; start[pc] = sy[k][0]
t = sum(c.values()); b = collections.Counter()
for pc, n in c.items(): b[(start[pc], (pc - start[pc]) // 256)] += n
print(t, 'samples'); [print('%5.1f%%  %x+%x' % (100 * n / t, s, o * 256)) for (s, o), n in b.most_common(rows)]
q = '\n'.join('0x%x' % p for p in c); out = subprocess.run([N + 'llvm-symbolizer.exe', '--obj=' + SO, '-i', '-f', '-C'], input=q, capture_output=True, text=True, errors='replace').stdout.strip().split('\n\n')
L = collections.Counter()
for pc, o in zip(c, out): L[o.splitlines()[1].split('lib')[-1] if len(o.splitlines()) > 1 else '?'] += c[pc]
[print('%5.1f%%  %s' % (100 * n / t, k)) for k, n in L.most_common(10)]
B = collections.Counter(); C = collections.Counter(); V = collections.defaultdict(collections.Counter)
for pc, o in zip(c, out):
    r = o.splitlines(); f = [(r[i], r[i + 1].split(':')[-2]) for i in range(0, len(r) - 1, 2)]
    k = [x for x in f if 'operator' not in x[0]]; last = k[-2] if len(k) > 1 and k[-1][0].find('repare') >= 0 else k[-1]
    for x in reversed(f):
        if '::build' in x[0]: last = x; break
    V[last[0].split('(')[0]][last[1]] += c[pc]; B[last[0].split('(')[0]] += c[pc]
for k, n in B.most_common(8): print('%5.1f%%  %s :: %s' % (100 * n / t, k, ' '.join('%s=%.1f' % (l, 100 * m / t) for l, m in V[k].most_common(25))))
