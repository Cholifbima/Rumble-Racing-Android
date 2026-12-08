"""How even are the pictures? usage: python -I tools/pace.py FILE [FROM_SECOND TO_SECOND]   (game started with PS2_PACE=FILE)"""
import sys, collections, math
R = []
for l in open(sys.argv[1]):
    p = l.split()
    try:
        if p[0] in 'vmdps' and len(p) == (19 if p[0] == 'm' else 3): [float(x) for x in p[1:]]; R.append(p)
    except (ValueError, IndexError): pass # two threads wrote at once
t0 = float(R[0][1]); lo, hi = (float(sys.argv[2]), float(sys.argv[3])) if len(sys.argv) > 3 else (0, 1e9)
E = collections.defaultdict(list)
for r in R:
    t = float(r[1]) - t0
    if lo * 1000 <= t <= hi * 1000: E[r[0]].append((t, r[2:]))
def gaps(k):
    ts = sorted(t for t, _ in E[k]); d = [b - a for a, b in zip(ts, ts[1:])]
    if not d: return print(k, 'none')
    s = sorted(d); n = len(d); print('%s n %d rate %.2f/s  p1 %.1f p50 %.1f p95 %.1f p99 %.1f max %.1f ms' % (k, n, 1000 * n / (ts[-1] - ts[0]), *[s[min(n - 1, int(n * q))] for q in (.01, .5, .95, .99)], s[-1]))
for k in 'vmdps': gaps(k)
hold = collections.Counter(); run = 1; s = E['s']
for a, b in zip(s, s[1:]):
    if a[1] == b[1]: run += 1
    else: hold[run] += 1; run = 1
n = sum(hold.values()); print('shown for N swaps:', dict(sorted(hold.items())), 'uneven %.1f%%' % (100 * (n - hold[1]) / max(n, 1)), 'published', len(E['p']), 'shown', n)
m = [list(map(float, r)) for _, r in E['m']]
same = sum(a[1:] == b[1:] for a, b in zip(m, m[1:])); print('view matrices', len(m), 'identical to the one before', same)
step = [math.dist(a[1:], b[1:]) for a, b in zip(m, m[1:])]
r = [abs(step[i] - (step[i-1] + step[i+1]) / 2) / max(1e-9, (step[i-1] + step[i+1]) / 2) for i in range(1, len(step) - 1)]
if r: r.sort(); print('step unevenness: p50 %.0f%% p90 %.0f%%' % (100 * r[len(r)//2], 100 * r[int(len(r)*.9)]))
print('steps', ' '.join('%.3g' % x for x in step[:40]))
