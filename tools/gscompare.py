"""Replay GS captures on both renderers and compare. usage: python tools/gscompare.py OUTDIR CAPTURE...   (needs numpy, PIL)"""
import os, sys, subprocess, numpy as np
from PIL import Image
R = os.path.dirname(os.path.dirname(os.path.abspath(__file__))); X = os.path.join(R, 'toolchain', 'b-run', 'ps2xRuntime', 'ps2EntryRunner.exe')
out = sys.argv[1]; os.makedirs(out, exist_ok=True)
for c in sys.argv[2:]:
    n = os.path.basename(c); im = []
    for hw in '01':
        o = os.path.abspath(os.path.join(out, f'{n}-{hw}.ppm'))
        e = dict(os.environ, PS2_GS_GPU='vulkan', PS2_GS_HW=hw, PS2_GS_REPLAY=os.path.abspath(c), PS2_GS_REPLAY_OUT=o, PS2_GS_REPLAY_WAIT='1')
        if hw == '1': e.setdefault('PS2_HW_MIPS', '0')
        else: e['PS2_GS_GPU_ASYNC_PRESENT'] = '0'
        r = subprocess.run([X], env=e, capture_output=True, text=True, cwd=os.path.dirname(X), creationflags=0x08000000, timeout=120)
        print(n, hw, r.returncode, [l for l in (r.stdout + r.stderr).splitlines() if 'replay' in l or 'GS HW' in l][-8:])
        im.append(Image.open(o).convert('RGB') if os.path.exists(o) else None); os.path.exists(o) and os.remove(o)
    if None in im: continue
    if im[0].size != im[1].size: im[1].save(os.path.join(out, n + '-hd.png')); im[1] = im[1].resize(im[0].size, Image.BOX)
    a, b = (np.asarray(i).astype(int) for i in im); d = np.abs(a - b)
    print('   mean diff %.3f  >16: %.3f%%' % (d.mean(), (d.max(2) > 16).mean() * 100))
    Image.fromarray(np.vstack([a, b, np.clip(d * 4, 0, 255)]).astype('uint8')).save(os.path.join(out, n + '.png'))
