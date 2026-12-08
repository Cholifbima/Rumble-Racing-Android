"""Walk EA chunk containers. usage: python -I tools/chunks.py FILE... ; prints tag counts and resource types."""
import sys, struct, collections
def walk(d):
    p = 0
    while p + 8 <= len(d):
        if p % 0x6000 == 0x5ffc and d[p:p + 4] in (b'LLIF', b'DDAP'): p += 4; continue  # bare 4-byte pad at grid end
        tag = d[p:p + 4][::-1]; n, = struct.unpack_from('<I', d, p + 4)
        if n < 8 or p + n > len(d) or not all(32 <= c < 127 for c in tag):
            yield p, b'!BAD', 0; return
        yield p, tag, n
        p += n
if __name__ == '__main__':
    for fn in sys.argv[1:]:
        d = open(fn, 'rb').read(); c = collections.Counter(); r = collections.Counter(); bad = ''
        for p, t, n in walk(d):
            if t == b'!BAD': bad = f'BAD at {p:#x} {d[p:p+16].hex()}'; break
            k = t.decode()
            if t == b'SHOC':
                s = d[p + 16:p + 20][::-1].decode('latin1'); k += '/' + s
                if s == 'SHDR':
                    r[d[p + 24:p + 28][::-1].decode('latin1')] += 1
            c[k] += 1
        print(fn.split('/')[-1], len(d), dict(c), 'RES', dict(r), bad or 'OK')
