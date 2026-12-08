"""Boot the game normally, send keys to its window, save labelled captures. usage: python -I tools/tour.py OUTDIR STEP...
STEP: wait:SECONDS | key:NAME[:HOLD] | shot:LABEL   env RR_SET='K=V K=V'"""
import os, sys, time, subprocess, ctypes, shutil
from ctypes import wintypes as w
R = os.path.dirname(os.path.dirname(os.path.abspath(__file__))); D = os.path.join(R, 'toolchain', 'b-run', 'ps2xRuntime'); out = sys.argv[1]; os.makedirs(out, exist_ok=True)
u = ctypes.windll.user32; u.PostMessageW.argtypes = [w.HWND, w.UINT, w.WPARAM, w.LPARAM]
K = dict(enter=(0x0d, 0x1c), x=(0x58, 0x2d), z=(0x5a, 0x2c), c=(0x43, 0x2e), v=(0x56, 0x2f), up=(0x26, 0x148), down=(0x28, 0x150), left=(0x25, 0x14b), right=(0x27, 0x14d))
v = 'PS2_RUMBLE_NATIVE_VU'
e = dict(os.environ, PS2_GS_GPU='vulkan', PS2_WINDOW_WIDTH='1280', PS2_WINDOW_HEIGHT='720', PS2_DISPLAY_ASPECT='4:3', PS2_INSPECTOR_FILE=os.path.join(D, 'inspector.json'), PS2_INSPECTOR_FRAME='1')
e.update({k: '1' for k in [v] + [v + '_' + x for x in 'CLIP REFLECT LIT REFLECT_LIT DUAL_BASIS QUAD'.split()] + 'PS2_GS_GPU_ASYNC_PRESENT PS2_GS_ASYNC_LOCAL_COPY PS2_GS_ASYNC_TEXFLUSH PS2_GS_DEPTH_PREFETCH PS2_GS_NO_DRAW_DEBUG PS2_GRAPHICS_THREADS'.split()})
e.update(a.split('=', 1) for a in os.environ.get('RR_SET', '').split())
o = open(os.path.join(R, 'toolchain', 'bench-tour.log'), 'w')
p = subprocess.Popen([os.path.join(D, 'ps2EntryRunner.exe'), os.path.join(R, 'extracted', 'disc', 'SLUS_201.74')], cwd=D, env=e, stdout=o, stderr=o, creationflags=0x08000000)
def win():
    r = []
    @ctypes.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)
    def cb(h, _):
        q = w.DWORD(); u.GetWindowThreadProcessId(h, ctypes.byref(q))
        if q.value == p.pid and u.IsWindowVisible(h): r.append(h)
        return True
    u.EnumWindows(cb, 0); return r[0] if r else None
t0 = time.time()
for s in sys.argv[2:]:
    a = s.split(':')
    if p.poll() is not None: print('EXITED', p.poll(), 'before', s); break
    if a[0] == 'wait': time.sleep(float(a[1]))
    elif a[0] == 'key':
        vk, sc = K[a[1]]; h = win(); l = 1 | (sc & 0xff) << 16 | (sc >> 8) << 24
        u.PostMessageW(h, 0x100, vk, l); time.sleep(float(a[2]) if len(a) > 2 else .2); u.PostMessageW(h, 0x101, vk, l | 0xC0000000)
    elif a[0] == 'shot':
        for src, sfx in (('inspector.png', ''), ('inspector.frames.png', '-seq')):
            try: shutil.copy(os.path.join(D, src), os.path.join(out, a[1] + sfx + '.png'))
            except OSError as x: print(x)
        print('%.0fs %s' % (time.time() - t0, a[1]))
if p.poll() is None: p.terminate(); p.wait()
