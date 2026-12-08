"""Make wide versions of the menu pictures. usage: python tools/widebg.py BIMGDIR OUTDIR
BIMGDIR: output of rres.py ... Bimg; needs ffmpeg, numpy, opencv. The result stays on the player's own device."""
import sys, os, re, glob, subprocess
import numpy as np, cv2
src, out = sys.argv[1], sys.argv[2]; os.makedirs(out, exist_ok=True)
W, H, CROP = 1600, 720, 418            # shown size; source rows used (the rest is a black fade)
pics = {}
for f in glob.glob(os.path.join(src, '*-Bimg-*.IPU')):
    i = int(re.search(r'Bimg-(\d+)-', f).group(1))
    raw = subprocess.run(['ffmpeg', '-v', 'quiet', '-f', 'ipu', '-i', f, '-frames:v', '1', '-f', 'rawvideo', '-pix_fmt', 'bgr24', '-'], capture_output=True).stdout
    pics[i] = np.frombuffer(raw, np.uint8)[:512 * 448 * 3].reshape(448, 512, 3).astype(np.float32)
LOGO = [0, 11, 12, 13, 14, 15, 17, 18, 20, 21, 22]; NOBADGE = [4]
def lift(ids, box):
    """alpha and premultiplied colour of what all these pictures share inside box: I = a*F + (1-a)*B"""
    x0, y0, x1, y1 = box; m = np.zeros((448, 512), np.uint8); m[y0:y1, x0:x1] = 255
    I = np.stack([pics[i] for i in ids]); B = np.stack([cv2.inpaint(pics[i].astype(np.uint8), m, 5, cv2.INPAINT_TELEA) for i in ids]).astype(np.float32)
    Im, Bm = I.mean(0), B.mean(0); dI, dB = I - Im, B - Bm
    s = np.clip((dI * dB).sum((0, 3)) / ((dB * dB).sum((0, 3)) + 60), 0, 1)
    sd = np.clip(np.sqrt((dI ** 2).mean((0, 3)) / ((dB ** 2).mean((0, 3)) + 1)), 0, 1)
    a = np.clip((1 - np.maximum(s, sd * 0.9)) * 1.3 - 0.1, 0, 1); a = cv2.GaussianBlur(a, (3, 3), 0) * (m > 0)
    pre = Im - (1 - a[..., None]) * Bm
    return a, np.clip(pre, 0, 255 * a[..., None])
def grow(m, n): return cv2.dilate(m.astype(np.uint8) * 255, cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (n, n)))
la, lf = lift(LOGO, (14, 14, 436, 66)); ba, bf = lift([i for i in pics if i not in NOBADGE], (424, 12, 502, 90))
# the wide picture's columns: the plain right edge is pulled out further than the rest
t = np.linspace(0, 1, W); cols = t + 0.035 * np.sin(2 * np.pi * t) * 0 ; mapx = np.tile((cols * 511).astype(np.float32), (H, 1)); mapy = np.tile(np.linspace(0, CROP - 1, H).astype(np.float32)[:, None], (1, W))
K = H / CROP; KX = K * 448 / 512 * 4 / 3   # source pixel -> shown pixel with the 4:3 shape kept
def paste(dst, a, pre, box, cx, cy, k=1.0):
    x0, y0, x1, y1 = box; w, h = int((x1 - x0) * KX * k), int((y1 - y0) * K * k); X, Y = int(cx - w / 2), int(cy - h / 2)
    A = cv2.resize(a[y0:y1, x0:x1], (w, h), interpolation=cv2.INTER_CUBIC).clip(0, 1)[..., None]; P = cv2.resize(pre[y0:y1, x0:x1], (w, h), interpolation=cv2.INTER_CUBIC)
    sx, sy = max(0, -X), max(0, -Y); d = dst[Y + sy:Y + h, X + sx:X + w]; A = A[sy:sy + d.shape[0], sx:sx + d.shape[1]]; P = P[sy:sy + d.shape[0], sx:sx + d.shape[1]]; d[:] = d * (1 - A) + P
thumbs = b''
for i in sorted(pics):
    p = pics[i]; hole = np.zeros((448, 512), bool); logo = i in LOGO; badge = i not in NOBADGE
    if logo: hole |= grow(cv2.morphologyEx((la > 0.15).astype(np.uint8), cv2.MORPH_OPEN, np.ones((3, 3), np.uint8)) > 0, 19) > 0
    if badge: hole |= grow(cv2.morphologyEx((ba > 0.15).astype(np.uint8), cv2.MORPH_OPEN, np.ones((3, 3), np.uint8)) > 0, 13) > 0
    g = p[..., :2].mean(-1); tall = np.zeros_like(hole); box = (418, 88, 498, 432)
    top = g - cv2.medianBlur(g.astype(np.uint8), 31).astype(np.float32); rel = p[..., :2].min(-1) - p[..., 2]; rel = rel - cv2.medianBlur(np.clip(rel + 128, 0, 255).astype(np.uint8), 31).astype(np.float32) + 128
    hit = (rel > 16) & (top > 8); tall[box[1]:box[3], box[0]:box[2]] = hit[box[1]:box[3], box[0]:box[2]]
    n, lab, st, _ = cv2.connectedComponentsWithStats(grow(tall, 7), 8)
    keep = np.zeros_like(hole)
    for c in range(1, n):
        if st[c, 4] > 160: keep |= lab == c
    tm = grow(keep, 7) > 0; hole |= tm
    clean = cv2.inpaint(p.astype(np.uint8), hole.astype(np.uint8) * 255, 4, cv2.INPAINT_TELEA).astype(np.float32)
    soft = cv2.GaussianBlur(clean, (0, 0), 2); hm = cv2.GaussianBlur(hole.astype(np.float32), (0, 0), 2)[..., None]; clean = clean * (1 - hm) + soft * hm
    wide = cv2.remap(clean, mapx, mapy, cv2.INTER_CUBIC); wide = cv2.bilateralFilter(wide, 5, 12, 3)
    wide += 0.6 * (wide - cv2.GaussianBlur(wide, (0, 0), 2.2))
    if tm.any():
        a = cv2.GaussianBlur(grow(keep, 3).astype(np.float32) / 255, (0, 0), 1.5); paste(wide, a, p * a[..., None], (410, 80, 512, 440), 1448, K * 276)
    if logo: paste(wide, la, lf, (10, 10, 440, 70), 690, K * 44, 1.42)
    if badge: paste(wide, ba, bf, (420, 8, 506, 94), 1470, K * 56, 1.3)
    wide = wide.clip(0, 255).astype(np.uint8)
    full = cv2.copyMakeBorder(wide, 0, int(round(H * 512 / 448)) - H, 0, 0, cv2.BORDER_REPLICATE)
    cv2.imwrite(os.path.join(out, '%02d.png' % i), full, [cv2.IMWRITE_PNG_COMPRESSION, 9])
    thumbs += cv2.resize(p[:, :, ::-1], (8, 8), interpolation=cv2.INTER_AREA).clip(0, 255).astype(np.uint8).tobytes()
open(os.path.join(out, 'index.bin'), 'wb').write(thumbs)
