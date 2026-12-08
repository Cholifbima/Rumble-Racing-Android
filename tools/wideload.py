"""Wide loading pictures. usage: python tools/wideload.py LSCPNGDIR OUTDIR (after widebg.py: appends to its index.bin)"""
import sys, os, glob
import numpy as np, cv2
src, out = sys.argv[1], sys.argv[2]
W, H = 1600, 720; C = 480              # half of the 4:3 picture's width in the middle of the wide one
NOTE = {  # painted words to take out (x, y, w, h in the 512 x 448 picture)
 'HELPX1': [(60,86,400,46),(60,138,400,52),(60,192,400,64),(60,348,350,52)], 'HELPX2': [(60,86,400,50),(60,140,400,56),(60,200,400,64),(30,348,390,52)],
 'HELPX3': [(40,100,440,70),(40,176,440,74),(60,348,350,52)], 'HELPX4': [(60,82,400,56),(40,146,440,62),(60,208,400,64),(60,348,350,52)],
 'HELPX5': [(50,82,420,56),(40,140,430,56),(50,204,420,64),(60,348,350,52)], 'HELPX6A': [(20,110,460,150),(40,348,380,52)], 'HELPX6B': [(20,110,460,150),(40,348,380,52)],
 'HELPX6C': [(20,110,460,150),(40,348,380,52)], 'HELPX7': [(40,110,440,150),(50,348,380,52)]}
index = open(os.path.join(out, 'index.bin'), 'rb').read()[:24 * 192]; number = 24
CUT = {'SPLASH1': .93, 'FE': .84}
for f in sorted(glob.glob(os.path.join(src, '*.png'))):
    name = os.path.basename(f)[:-4]; p = cv2.imread(f); index += cv2.resize(p[:, :, ::-1], (8, 8), interpolation=cv2.INTER_AREA).tobytes()
    p0 = p.copy(); hole = np.zeros((448, 512), np.uint8); badge = None
    if name in NOTE:
        g = p.min(-1); top = g.astype(int) - cv2.medianBlur(g, 25).astype(int)
        for x, y, w, h in NOTE[name]: hole[y:y + h, x:x + w] |= ((top[y:y + h, x:x + w] > 14) * 255).astype(np.uint8)
        hole = cv2.dilate(hole, np.ones((5, 5), np.uint8)); badge = (442, 362, 38)
        if not name.startswith('HELPX6') and name != 'HELPX7':   # the icons: drawn again by the game
            c = cv2.HoughCircles(cv2.GaussianBlur(p[80:275].max(-1), (3, 3), 0), cv2.HOUGH_GRADIENT, 1, 40, param1=120, param2=22, minRadius=18, maxRadius=30)
            for x, y, r in (c[0] if c is not None else []):
                if x < 150: cv2.circle(hole, (int(x), int(y) + 80), int(r) + 6, 255, -1)
    if name in ('HELP1', 'HELP2', 'HELP3'):
        hole[95:285, 20:500] = 255; hole[325:440, 40:480] = 255
        soft = cv2.GaussianBlur(cv2.medianBlur(p, 41), (0, 0), 14); m = cv2.GaussianBlur(hole, (0, 0), 8)[..., None] / 255.; p = (p * (1 - m) + soft * m).astype(np.uint8); badge = (464, 51, 38)
    elif hole.any():
        q = cv2.inpaint(p, hole, 5, cv2.INPAINT_TELEA); m = cv2.GaussianBlur(hole, (0, 0), 2)[..., None] / 255.; p = (cv2.GaussianBlur(q, (0, 0), 2) * m + q * (1 - m)).astype(np.uint8)
    if badge:
        m = np.zeros((448, 512), np.uint8); cv2.ellipse(m, badge[:2], (40, 45), 0, 0, 360, 255, -1); p = cv2.inpaint(p, m, 5, cv2.INPAINT_TELEA)
    c = CUT.get(name, .86); t = np.abs(np.arange(W) + .5 - W / 2); rem = W / 2 - C * c; k = np.clip((t - C * c) / rem, 0, 1); pw = rem / (C * (1 - c))
    s = np.where(t <= C * c, t / C, c + (1 - c) * (1 - (1 - k) ** pw)) * np.sign(np.arange(W) + .5 - W / 2)
    mapx = np.tile(((s + 1) / 2 * 511).astype(np.float32), (H, 1)); mapy = np.tile(np.linspace(0, 447, H).astype(np.float32)[:, None], (1, W))
    w = cv2.remap(p, mapx, mapy, cv2.INTER_CUBIC).astype(np.float32); w = cv2.bilateralFilter(w, 5, 12, 3); w += .6 * (w - cv2.GaussianBlur(w, (0, 0), 2.2))
    for sg, lo in ((6, 0.0), (18, .2), (40, .45)):  # softer towards the edges
        a = np.clip((k - lo) / .25, 0, 1)[None, :, None]; w = w * (1 - a) + cv2.GaussianBlur(w, (0, 0), sg) * a
    w *= 1 - .55 * np.clip(k, 0, 1)[None, :, None] ** 1.5
    if badge:
        x, y, r = badge; m = np.zeros((448, 512), np.float32); cv2.ellipse(m, (x, y), (36, 41), 0, 0, 360, 1, -1); m = cv2.GaussianBlur(m, (0, 0), 1)
        x0, y0, x1, y1 = x - 44, max(0, y - 50), min(512, x + 44), y + 50; kx, ky = 2 * C / 512, H / 448; sz = (int((x1 - x0) * kx), int((y1 - y0) * ky)); X, Y = int(W / 2 - C + x0 * kx), int(y0 * ky)
        A = cv2.resize(m[y0:y1, x0:x1], sz)[..., None]; w[Y:Y + sz[1], X:X + sz[0]] = w[Y:Y + sz[1], X:X + sz[0]] * (1 - A) + cv2.resize(p0[y0:y1, x0:x1], sz, interpolation=cv2.INTER_CUBIC) * A
    cv2.imwrite(os.path.join(out, '%02d.png' % number), cv2.copyMakeBorder(w.clip(0, 255).astype(np.uint8), 0, 823 - H, 0, 0, cv2.BORDER_REPLICATE), [cv2.IMWRITE_PNG_COMPRESSION, 9]); number += 1
open(os.path.join(out, 'index.bin'), 'wb').write(index)

# The opening screen (MC_STATE.LSC, decoded with ffmpeg -f ipu beside the folder as mc_state.png): only the middle, behind the dark panel, gets wider.
f = os.path.join(os.path.dirname(os.path.abspath(src)), 'mc_state.png')
if os.path.exists(f):
    p = cv2.imread(f); index += cv2.resize(p[:, :, ::-1], (8, 8), interpolation=cv2.INTER_AREA).tobytes()
    p[386:] = 0
    x = np.arange(512); bump = np.exp(-((x - 268) / 62.) ** 2); d = 1.875 + bump * (W - 512 * 1.875) / bump.sum(); at = np.concatenate([[0], np.cumsum(d)])
    mapx = np.tile(np.interp(np.arange(W) + .5, at, np.arange(513) - .5).astype(np.float32), (H, 1)); mapy = np.tile(np.linspace(0, 447, H).astype(np.float32)[:, None], (1, W))
    w = cv2.remap(p, mapx, mapy, cv2.INTER_CUBIC, borderMode=cv2.BORDER_REPLICATE).astype(np.float32); w = cv2.bilateralFilter(w, 5, 12, 3); w += .6 * (w - cv2.GaussianBlur(w, (0, 0), 2.2))
    cv2.imwrite(os.path.join(out, '%02d.png' % number), cv2.copyMakeBorder(w.clip(0, 255).astype(np.uint8), 0, 823 - H, 0, 0, cv2.BORDER_REPLICATE), [cv2.IMWRITE_PNG_COMPRESSION, 9])
    open(os.path.join(out, 'index.bin'), 'wb').write(index)
