"""Per-second fps of the game running on the phone (inspector.json over adb). usage: python -I tools/hpfps.py SECONDS"""
import subprocess, json, time, sys
J = '/sdcard/Android/data/com.rumble.port/files/inspector.json'; last = None; end = time.time() + float(sys.argv[1])
while time.time() < end:
    time.sleep(.7)
    try: s = json.loads(subprocess.run(['adb', 'shell', 'cat', J], capture_output=True).stdout)['snapshot']
    except Exception: continue
    if last and s['captured_unix_ms'] <= last['captured_unix_ms']: continue
    if last:
        dt = (s['captured_unix_ms'] - last['captured_unix_ms']) / 1000; b, a = s['graphics']['backend'], last['graphics']['backend']
        n = s['pad']['ports'][0][0]['read_count'] - last['pad']['ports'][0][0]['read_count']
        print('dt%4.1f logic%5.1f show%5.1f draws/f%6.0f up%3d cpu%3d' % (dt, n / dt, (b['readbacks'] - a['readbacks']) / dt, (b['gpu_draws'] - a['gpu_draws']) / max(n, 1), b['uploads'] - a['uploads'], b['cpu_draws'] - a['cpu_draws']), flush=True)
    last = s
