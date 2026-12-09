"""Re-encode the MPEG2 video inside an FLM film at a lower bitrate and rebuild the file.
usage: python -I tools/flmshrink.py IN.FLM OUT.FLM [KBPS=1500]
FLM: 0x6000 blocks; audio blocks hold one VAGM chunk, video blocks hold MPG2 chunks (64-byte header: u32 time, 0, 0,
u32 payload length, then zeros; payload is the next piece of one MPEG2 elementary stream). A chunk's time follows the
picture its first byte belongs to, so the new chunks take the time the old ones had at that picture. Audio blocks keep
their place against the video times. Needs ffmpeg. Only for your own disc."""
import bisect, os, struct, subprocess, sys, tempfile

BLOCK = 0x6000


def blocks(d):
    out = []
    for b in range(0, len(d), BLOCK):
        p, end, items = b, b + BLOCK, []
        while p + 8 <= end:
            tag = d[p:p + 4][::-1]
            if tag in (b'FILL', b'PADD') and (p + 4 == end or struct.unpack_from('<I', d, p + 4)[0] < 8): break
            n, = struct.unpack_from('<I', d, p + 4)
            if tag in (b'FILL', b'PADD'): p += n; continue
            assert tag in (b'MPG2', b'VAGM') and p + n <= end, (b, tag, n)
            items.append((tag, d[p:p + n])); p += n
        kinds = {t for t, _ in items}
        assert len(kinds) <= 1, ('mixed block', b)
        out.append(items)
    return out


def pictures(es):
    at, i = [], 0
    while (i := es.find(b'\x00\x00\x01\x00', i)) >= 0: at.append(i); i += 4
    return at


def main(src, dst, kbps=1500):
    d = open(src, 'rb').read(); assert len(d) % BLOCK == 0
    old = blocks(d)
    es = bytearray(); marks = []
    for items in old:
        for tag, c in items:
            if tag == b'MPG2':
                ts, _, _, n = struct.unpack_from('<4I', c, 8); marks.append((len(es), ts)); es += c[64:64 + n]
    head = next(c for items in old for t, c in items if t == b'MPG2')[:64]
    pics = pictures(es)
    # The disc's times follow the byte position at a steady 4 Mbit/s (1/300 s units, 10 per picture), so they sit
    # within a picture or two of "start + 10 x picture". The smaller stream keeps the picture-based time instead.
    offs = sorted(ts - 10 * bisect.bisect_right(pics, at) for at, ts in marks)
    start = offs[len(offs) // 2]
    def time_of(f): return start + 10 * f

    with tempfile.TemporaryDirectory() as tmp:
        a, b = os.path.join(tmp, 'a.m2v'), os.path.join(tmp, 'b.m2v')
        open(a, 'wb').write(es)
        aspect = '4:3'
        subprocess.run(['ffmpeg', '-loglevel', 'error', '-y', '-i', a, '-c:v', 'mpeg2video', '-b:v', f'{kbps}k', '-maxrate', '4000k',
                        '-bufsize', '1835k', '-g', '15', '-bf', '2', '-pix_fmt', 'yuv420p', '-aspect', aspect, '-f', 'mpeg2video', b], check=True)
        new = open(b, 'rb').read()
    npics = pictures(new)
    assert len(npics) == len(pics), ('frame count changed', len(pics), len(npics))

    PAY = 4096 - 64
    chunks = []
    for at in range(0, len(new), PAY):
        piece = new[at:at + PAY]; ts = time_of(bisect.bisect_right(npics, at))
        h = bytearray(head); struct.pack_into('<I', h, 4, 64 + (len(piece) + 3) // 4 * 4); struct.pack_into('<I', h, 8, ts); struct.pack_into('<I', h, 20, len(piece))
        chunks.append((ts, bytes(h) + piece + b'\0' * (-len(piece) % 4)))

    out, cur = bytearray(), bytearray()
    def close():
        nonlocal cur
        if not cur: return
        r = BLOCK - len(cur)
        if r >= 8: cur += b'LLIF' + struct.pack('<I', r) + b'\0' * (r - 8)
        elif r == 4: cur += b'LLIF'
        out.extend(cur); cur = bytearray()
    k, last = 0, 0
    for items in old:
        if items and items[0][0] == b'VAGM':
            close()
            for _, c in items: cur += c
            close(); continue
        for _, c in items: last = max(last, struct.unpack_from('<I', c, 8)[0])
        while k < len(chunks) and chunks[k][0] <= last:
            c = chunks[k][1]
            if len(cur) + len(c) > BLOCK: close()
            cur += c; k += 1
    for _, c in chunks[k:]:
        if len(cur) + len(c) > BLOCK: close()
        cur += c
    close()
    open(dst, 'wb').write(out)
    print(f'{os.path.basename(src)}: {len(d) / 2**20:.1f} MB -> {len(out) / 2**20:.1f} MB, {len(pics)} pictures, video {len(es) / 2**20:.1f} -> {len(new) / 2**20:.1f} MB')


if __name__ == '__main__':
    if len(sys.argv) < 3: sys.exit(__doc__)
    main(sys.argv[1], sys.argv[2], int(sys.argv[3]) if len(sys.argv) > 3 else 1500)
