"""Repeatable AI-driven race benchmark. usage: python -I tools/bench.py NAME WARMUP SECONDS [K=V ...]   (frame PNGs off unless PS2_INSPECTOR_FRAME=1)"""
import os, sys, json, time, subprocess
R = os.path.dirname(os.path.dirname(os.path.abspath(__file__))); D = os.path.join(R, 'toolchain', 'b-run', 'ps2xRuntime'); J = os.path.join(D, 'inspector.json')
name, warm, secs = sys.argv[1], float(sys.argv[2]), float(sys.argv[3])
e = dict(os.environ, PS2_GS_GPU='d3d11', PS2_GS_DEPTH_PREFETCH='1', PS2_WINDOW_WIDTH='1280', PS2_WINDOW_HEIGHT='720', PS2_DISPLAY_ASPECT='4:3', PS2_INSPECTOR_FILE=J, PS2_INSPECTOR_FRAME='0', PS2_RUMBLE_DEV_RACE='0 0 0', PS2_RUMBLE_DEV_AI='no-mercy', PS2_INSPECTOR_WATCHES='phase=0x1f21e4:4')
e.update(a.split('=', 1) for a in sys.argv[4:])
if os.path.exists(J): os.remove(J)
o = open(os.path.join(R, 'toolchain', f'bench-{name}.log'), 'w')
p = subprocess.Popen([os.path.join(D, 'ps2EntryRunner.exe'), os.path.join(R, 'extracted', 'disc', 'SLUS_201.74')], cwd=D, env=e, stdout=o, stderr=o, creationflags=0x08000000)
def rd():
    try: return json.load(open(J))['snapshot']
    except Exception: return None
f = lambda s: (s['pad']['ports'][0][0]['read_count'], s['graphics']['backend']['gpu_draws'], s['kernel']['ee_cycle'] / 1e6)
t0 = time.time(); last = None; rows = []
while time.time() - t0 < warm + secs and p.poll() is None:
    time.sleep(1); s = rd()
    if not s or (last and s['captured_unix_ms'] <= last['captured_unix_ms']): continue
    if last:
        dt = (s['captured_unix_ms'] - last['captured_unix_ms']) / 1000; r = [(b - a) / dt for a, b in zip(f(last), f(s))]
        if time.time() - t0 > warm: rows.append(r)
    last = s
print(name, 'exit' if p.poll() is not None else 'ok', p.poll(), 'samples', len(rows))
if rows:
    c = sorted(r[0] for r in rows); print('  fps avg %.1f  min %.1f  median %.1f  max %.1f | draws/s %.0f | EE %.0f MHz (%.0f%% of PS2)' % (sum(c) / len(c), c[0], c[len(c) // 2], c[-1], sum(r[1] for r in rows) / len(rows), sum(r[2] for r in rows) / len(rows), sum(r[2] for r in rows) / len(rows) / 2.949))
if last: print('  watch', last['memory_watches'], last['graphics']['backend'])
if p.poll() is None and '--profile' in os.environ.get('RR_BENCH', ''): subprocess.run([sys.executable, '-I', os.path.join(R, 'tools', 'sampler.py'), str(p.pid), os.path.join(D, 'ps2EntryRunner.map'), '8'])
if p.poll() is None: p.terminate(); p.wait()
