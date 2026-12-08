r"""Read the raw 2352-byte-sector BIN: hash, list, extract ISO9660 files.
usage: python -I tools/disc.py BIN {hash|list|extract OUTDIR}"""
import sys, os, struct, hashlib, zlib
def main():
    path, cmd = sys.argv[1], sys.argv[2]
    f = open(path, 'rb')
    if cmd == 'hash':
        m, s, c = hashlib.md5(), hashlib.sha1(), 0
        while b := f.read(1 << 22):
            m.update(b); s.update(b); c = zlib.crc32(b, c)
        print(f'size {f.tell()}\ncrc32 {c:08x}\nmd5 {m.hexdigest()}\nsha1 {s.hexdigest()}'); return
    head = f.read(16)
    assert head[:12] == b'\0' + b'\xff' * 10 + b'\0', 'not a raw 2352 image'
    off = 24 if head[15] == 2 else 16
    print(f'mode {head[15]}')
    def sec(n, cnt=1):
        f.seek(n * 2352); r = f.read(2352 * cnt)
        return b''.join(r[i + off:i + off + 2048] for i in range(0, len(r), 2352))
    pvd = sec(16); assert pvd[1:6] == b'CD001'
    def walk(lba, size, base):
        d = sec(lba, (size + 2047) // 2048); p = 0
        while p < size:
            n = d[p]
            if not n: p = (p // 2048 + 1) * 2048; continue
            l, = struct.unpack_from('<I', d, p + 2); z, = struct.unpack_from('<I', d, p + 10)
            name = d[p + 33:p + 33 + d[p + 32]]
            if name not in (b'\0', b'\1'):
                nm = name.decode('ascii', 'replace').split(';')[0]
                if any(x in nm for x in ('/', chr(92), ':')) or nm in ('.', '..'): raise ValueError(nm)
                full = base + nm
                if d[p + 25] & 2: yield from walk(l, z, full + '/')
                else: yield full, l, z
            p += n
    print('volume', pvd[40:72].decode().strip())
    for name, l, z in walk(*struct.unpack_from('<I4xI', pvd, 158), ''):
        print(f'{l:8d} {z:10d} {name}')
        if cmd == 'extract':
            o = os.path.join(sys.argv[3], name); os.makedirs(os.path.dirname(o) or '.', exist_ok=True)
            with open(o, 'wb') as w:
                left, n = z, l
                while left > 0:
                    b = sec(n, 512)[:left]
                    if not b: raise EOFError(name)
                    w.write(b); left -= len(b); n += 512
main()
