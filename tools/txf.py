"""Textures of a TXF file as PNGs. usage: python tools/txf.py FILE.TXF OUTDIR [swizzle]"""
import sys, struct, os
from PIL import Image
def load(d):
    p = 8; z = []; c = []
    while p + 8 <= len(d):
        t = d[p:p + 4]; n, = struct.unpack_from('<I', d, p + 4); b = d[p + 8:p + 8 + n]
        if t == b'ZTHE':
            for i in range(struct.unpack_from('<I', b)[0]): z.append(b[4 + i * 72:76 + i * 72])
        elif t == b'CLHE': c += [struct.unpack_from('<IHHI', b, i * 12) for i in range(n // 12)]
        elif t == b'TXDA': tx = b
        elif t == b'CLDA': cl = b
        p += 8 + n
    return z, c, tx, cl
def texture(e, c, tx, cl):
    off, = struct.unpack_from('<I', e); psm = e[48]; w, h = struct.unpack_from('<HH', e, 62); pal = e[68]
    po, _, _, pn = c[pal] if pal < len(c) else c[0]
    P = []
    for i in range(pn):
        j = i
        if pn == 256: j = (i & ~0x18) | (i & 8) << 1 | (i & 16) >> 1
        r, g, b, a = cl[po + j * 4:po + j * 4 + 4]; P.append((r, g, b, min(255, a * 2)))
    if psm == 0x13: ix = tx[off:off + w * h]
    elif psm == 0x14: ix = [v for x in tx[off:off + w * h // 2] for v in (x & 15, x >> 4)]
    else: return None
    im = Image.new('RGBA', (w, h)); im.putdata([P[v % len(P)] for v in ix]); return im
if __name__ == '__main__':
    z, c, tx, cl = load(open(sys.argv[1], 'rb').read()); os.makedirs(sys.argv[2], exist_ok=True); ims = []
    for i, e in enumerate(z):
        im = texture(e, c, tx, cl)
        if im: im.save(os.path.join(sys.argv[2], '%03d.png' % i)); ims.append((i, im))
    from PIL import ImageDraw
    S = Image.new('RGBA', (1300, 140 * ((len(ims) + 9) // 10)), (70, 70, 110, 255)); D = ImageDraw.Draw(S)
    for k, (i, im) in enumerate(ims):
        x, y = k % 10 * 130, k // 10 * 140; t = im.copy(); t.thumbnail((126, 126)); S.alpha_composite(t, (x, y + 12)); D.text((x, y), '%d %dx%d' % (i, *im.size))
    S.save(os.path.join(sys.argv[2], 'sheet.png')); print(len(ims), S.size)
