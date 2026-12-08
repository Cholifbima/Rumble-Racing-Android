"""App icon from the game's title picture: python -I tools/icon.py toolchain/lsc/SPLASH1.png toolchain/icon (Android resources; game art, do not commit)."""
import sys, os, cv2, numpy as np
src, out = sys.argv[1:3]; os.makedirs(out + '/mipmap-xxxhdpi', exist_ok=True)
a = cv2.imread(src).astype(np.float32)[:368]           # without the copyright line
N, K = 432, 432 / 108                                  # 108 dp
s = 68 * K / 462                                       # the logo is 462 wide
w, h = round(512 * s), round(368 * s * 1.08)
p = cv2.resize(a, (w, h), interpolation=cv2.INTER_AREA if s < 1 else cv2.INTER_LANCZOS4)
p = np.clip(p + 0.5 * (p - cv2.GaussianBlur(p, (0, 0), 1.0)), 0, 255)
cx, cy = round(264 * s), round(216 * s * 1.08)         # middle of the logo
x, y = N // 2 - cx, N // 2 - cy
# background: the glow behind the logo, blown up
yy, xx = np.mgrid[0:N, 0:N].astype(np.float32)
d = np.hypot((xx - N / 2) / 1.05, (yy - N * 0.42)) / (N * 0.42)
stops = [0, .35, .7, 1.0, 1.4]; cols = np.array([[90, 235, 250], [20, 165, 225], [8, 70, 150], [4, 18, 60], [2, 6, 22]], np.float32)
bg = np.stack([np.interp(d, stops, cols[:, c]) for c in range(3)], -1)
ang = np.arctan2(yy - N * .42, xx - N / 2); bg *= (1 + 0.10 * np.sin(ang * 18) * np.clip(d, 0, 1))[..., None]
cv2.imwrite(out + '/mipmap-xxxhdpi/icon_back.png', np.clip(bg, 0, 255).astype(np.uint8))
# the logo, cut out
m = np.full(a.shape[:2], cv2.GC_BGD, np.uint8)
m[108:326, 36:492] = cv2.GC_PR_BGD; m[158:290, 92:422] = cv2.GC_PR_FGD; m[118:152, 206:306] = cv2.GC_PR_FGD
m[170:240, 110:400] = cv2.GC_FGD
m[((a.max(2) > 150) & (a[..., 2] > 150) & (np.indices(m.shape)[0] > 150) & (m != cv2.GC_BGD))] = cv2.GC_FGD
cv2.grabCut(a.astype(np.uint8), m, None, np.zeros((1, 65)), np.zeros((1, 65)), 8, cv2.GC_INIT_WITH_MASK)
k = np.isin(m, (1, 3)).astype(np.uint8)
n, lab, st, _ = cv2.connectedComponentsWithStats(k); k = (lab == 1 + st[1:, 4].argmax()).astype(np.uint8)
inv = 1 - k; n, lab, st, _ = cv2.connectedComponentsWithStats(inv)
for i in range(1, n):
    if st[i, 4] < 900: k[lab == i] = 1
k = cv2.morphologyEx(k, cv2.MORPH_CLOSE, np.ones((5, 5), np.uint8))
yy, xx = np.indices(k.shape)                           # the sun beside the engine is not the logo
k[(xx > 110) & (xx < 203) & ((yy < 156) | ((yy < 170) & (a[..., 1] > 70) & (a[..., 0] < 0.6 * a[..., 1])))] = 0
al = cv2.resize(cv2.GaussianBlur(k.astype(np.float32), (0, 0), 1.0), (w, h), interpolation=cv2.INTER_AREA)
fg = np.zeros((N, N, 4), np.float32)
x0, y0, x1, y1 = max(x, 0), max(y, 0), min(x + w, N), min(y + h, N)
fg[y0:y1, x0:x1, :3] = p[y0 - y:y1 - y, x0 - x:x1 - x]; fg[y0:y1, x0:x1, 3] = al[y0 - y:y1 - y, x0 - x:x1 - x] * 255
sh = cv2.GaussianBlur(fg[..., 3], (0, 0), 7); A = fg[..., 3] / 255; S = np.clip(sh / 255 * .85, 0, 1) * (1 - A); t = A + S
fg[..., :3] *= (A / np.maximum(t, 1e-4))[..., None]; fg[..., 3] = t * 255
cv2.imwrite(out + '/mipmap-xxxhdpi/icon_front.png', np.clip(fg, 0, 255).astype(np.uint8))
pv = bg * (1 - t[..., None]) + fg[..., :3] * t[..., None]
yy, xx = np.mgrid[0:N, 0:N]
pv[np.hypot(xx - N / 2, yy - N / 2) > 36 * K] = 255
cv2.imwrite(out + '/../cap/icon.png', cv2.resize(np.clip(pv[72:-72, 72:-72], 0, 255).astype(np.uint8), None, fx=2, fy=2))
