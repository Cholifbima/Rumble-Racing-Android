"""Sample guest/present rates from inspector.json. usage: python -I tools/fps.py INSPECTOR SECONDS"""
import json, sys, time
def rd():
    for _ in range(20):
        try: return json.load(open(sys.argv[1]))
        except Exception: time.sleep(.05)
a = rd(); time.sleep(float(sys.argv[2])); b = rd()
A, B = a['snapshot'], b['snapshot']; dt = (B['captured_unix_ms'] - A['captured_unix_ms']) / 1000
f = lambda s: (s['pad']['ports'][0][0]['read_count'], s['graphics']['backend']['readbacks'], s['graphics']['backend']['gpu_draws'], s['kernel']['ee_cycle'])
print('dt %.1fs' % dt, dict(zip(('pad_reads/s', 'readbacks/s', 'draws/s', 'EE MHz (real PS2 294.9)'), [round((y - x) / dt / (1e6 if i == 3 else 1), 1) for i, (x, y) in enumerate(zip(f(A), f(B)))])), B['graphics']['backend'])
