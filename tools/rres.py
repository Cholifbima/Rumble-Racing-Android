"""Unpack resources from TRK / GLBLDATA.PS2. usage: python -I tools/rres.py FILE TYPE OUTDIR [SECTION]"""
import sys, os, struct
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from chunks import walk
def rdat(s, p, n):
    o = bytearray()
    while len(o) < n:
        a, b = s[p], s[p + 1]; p += 2
        if a & 0x88 == 0x88:
            k = a >> 4 & 7
            if not k: c = (a & 7) << 8 | b; o += s[p:p + c]; p += c
            else: o += bytes([o[-(k | (a & 7) << 3)]]) * (b + 3)
        else:
            c = a >> 4 & 7
            if c == 7: c += s[p]; p += 1
            c += 3; q = len(o) - ((a & 15) << 8 | b)
            if a & 0x80:
                q += 2
                for _ in range(c): o.append(o[q]); q -= 1
            else:
                for _ in range(c): o.append(o[q]); q += 1
    return bytes(o)
def resources(fn, want=None):
    """yields (section, type, index, name, data)"""
    d = open(fn, 'rb').read(); sect = -1; cur = None; names = {}
    for p, t, n in walk(d):
        if t == b'CTRL': sect += 1; names = {}
        if t != b'SHOC': continue
        s = d[p + 16:p + 20]
        if s == b'RDHS':
            ty = d[p + 24:p + 28][::-1].decode('latin1'); i, size = struct.unpack_from('<II', d, p + 28); cur = [ty, i, size, bytearray()]
        elif cur is not None:
            if cur[0] == 'RLst' or not want or cur[0] in want:
                cur[3] += d[p + 20:p + n] if s == b'TADS' else rdat(d, p + 24, struct.unpack_from('<I', d, p + 20)[0])
            if len(cur[3]) >= cur[2] > 0:
                ty, i, size, b = cur; b = bytes(b[:size]); cur = None
                if ty == 'RLst':
                    for k in range(struct.unpack_from('<I', b)[0]):
                        e = b[4 + k * 32:36 + k * 32]; names[e[:4][::-1].decode('latin1'), struct.unpack_from('<I', e, 4)[0]] = e[8:].split(b'\0')[0].decode('latin1')
                elif not want or ty in want: yield sect, ty, i, names.get((ty, i), ''), b
if __name__ == '__main__':
    fn, ty, out = sys.argv[1:4]; os.makedirs(out, exist_ok=True)
    for sect, t, i, name, b in resources(fn, {ty}):
        if len(sys.argv) > 4 and sect != int(sys.argv[4]): continue
        f = os.path.join(out, '%03d-%s-%d-%s' % (sect, t.strip(), i, name.split(':')[-1] or 'x')); open(f, 'wb').write(b); print(f, len(b), b[:32].hex())
