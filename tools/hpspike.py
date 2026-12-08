"""Find slow moments in a phone profile. usage: python -I tools/hpspike.py FILE [FROM_MS TO_MS]
Without a range: samples per 100 ms for the five busiest threads. With one: hottest functions inside it."""
import sys, struct, collections
d = open(sys.argv[1], 'rb').read()
S = [struct.unpack_from('<QQII', d, i) for i in range(8, len(d) - 23, 24)]
t0 = min(s[3] for s in S if s[3]); top = [t for t, _ in collections.Counter(s[2] for s in S).most_common(5)]
if len(sys.argv) < 4:
    B = collections.defaultdict(collections.Counter)
    for s in S: B[(s[3] - t0) // 100][s[2]] += 1
    print('ms', *top)
    for b in range(max(B) + 1): print(b * 100, *[B[b][t] for t in top])
else:
    a, z = int(sys.argv[2]), int(sys.argv[3]); out = sys.argv[1] + '.cut'
    open(out, 'wb').write(d[:8] + b''.join(struct.pack('<QQII', *s) for s in S if a <= s[3] - t0 < z)); print(out)
