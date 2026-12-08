"""Per-second timeline of an AI race. usage: python -I tools/stutter.py NAME SECONDS [K=V ...]  -> toolchain/stutter-NAME.csv"""
import os, sys, json, time, subprocess, ctypes
R = os.path.dirname(os.path.dirname(os.path.abspath(__file__))); D = os.path.join(R, 'toolchain', 'b-run', 'ps2xRuntime'); J = os.path.join(D, 'inspector.json')
name, secs = sys.argv[1], float(sys.argv[2])
e = dict(os.environ, PS2_GS_GPU='vulkan', PS2_WINDOW_WIDTH='1280', PS2_WINDOW_HEIGHT='720', PS2_DISPLAY_ASPECT='4:3', PS2_INSPECTOR_FILE=J, PS2_INSPECTOR_FRAME='0', PS2_RUMBLE_DEV_RACE='0 0 0', PS2_RUMBLE_DEV_AI='no-mercy')
v = 'PS2_RUMBLE_NATIVE_VU'
e.update({k: '1' for k in [v] + [v + '_' + x for x in 'CLIP REFLECT LIT REFLECT_LIT DUAL_BASIS QUAD'.split()] + 'PS2_GS_GPU_ASYNC_PRESENT PS2_GS_ASYNC_LOCAL_COPY PS2_GS_ASYNC_TEXFLUSH PS2_GS_DEPTH_PREFETCH PS2_GS_NO_DRAW_DEBUG PS2_GRAPHICS_THREADS'.split()})
e.update(a.split('=', 1) for a in sys.argv[3:])
if os.path.exists(J): os.remove(J)
o = open(os.path.join(R, 'toolchain', f'bench-{name}.log'), 'w')
p = subprocess.Popen([os.path.join(D, 'ps2EntryRunner.exe'), os.path.join(R, 'extracted', 'disc', 'SLUS_201.74')], cwd=D, env=e, stdout=o, stderr=o, creationflags=0x08000000)
dumped = 0; t0 = time.time(); last = None; rows = []
while time.time() - t0 < secs and p.poll() is None:
    time.sleep(.25)
    stale = time.time() - os.path.getmtime(J) if os.path.exists(J) else 0
    if stale > 1.8 and time.time() - dumped > 1.2 and time.time() - t0 > 6:
        dumped = time.time(); print('STALL %.1fs at t%.0f' % (stale, dumped - t0)); sys.stdout.flush()
        subprocess.run([sys.executable, '-I', os.path.join(R, 'tools', 'stacks.py'), str(p.pid), os.path.join(D, 'ps2EntryRunner.map'), '1'])
    try: s = json.load(open(J))['snapshot']
    except Exception: continue
    if last and s['captured_unix_ms'] <= last['captured_unix_ms']: continue
    if last:
        dt = (s['captured_unix_ms'] - last['captured_unix_ms']) / 1000; b, a = s['graphics']['backend'], last['graphics']['backend']
        n = s['pad']['ports'][0][0]['read_count'] - last['pad']['ports'][0][0]['read_count']
        rows.append((time.time() - t0, dt, n / dt, (b['gpu_draws'] - a['gpu_draws']) / max(n, 1), b['readbacks'] - a['readbacks'], b['uploads'] - a['uploads'], b['cpu_draws'] - a['cpu_draws'], (s['audio']['stereo_frames_submitted'] - last['audio']['stereo_frames_submitted']) / dt))
    last = s
print(name, 'exit', p.poll())
if p.poll() is None: p.terminate(); p.wait()
open(os.path.join(R, 'toolchain', f'stutter-{name}.csv'), 'w').write('t,dt,fps,draws_per_frame,readbacks,uploads,cpu_draws,audio_hz\n' + '\n'.join(','.join('%.1f' % x for x in r) for r in rows))
for r in rows: print('t%5.0f dt%4.1f fps%5.1f d/f%6.0f rb%4d up%3d cpu%4d aud%6.0f' % r)
