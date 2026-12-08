"""Parallel compile from compile_commands.json, skipping up-to-date objects. NMake then only links.
usage: python -I tools/pbuild.py BUILDDIR JOBS [FILTER]   (filter = comma list of CMake targets)"""
import sys, os, json, re, subprocess, concurrent.futures as cf
b, jobs = sys.argv[1], int(sys.argv[2]); flt = sys.argv[3].split(',') if len(sys.argv) > 3 else ['']
todo = []
for e in json.load(open(os.path.join(b, 'compile_commands.json'))):
    m = re.search(r'/Fo("?)(.+?\.(?:obj|pch))\1(?=\s)', e['command'])
    obj = os.path.join(e['directory'], m.group(2)) if m else None
    if not obj or not any(f + '.dir' in obj for f in flt) or 'cmake_pch' in e['file']: continue
    if os.path.exists(obj) and os.path.getmtime(obj) > os.path.getmtime(e['file']): continue
    todo.append((e, obj))
for e in json.load(open(os.path.join(b, 'compile_commands.json'))):  # precompiled headers first
    m = re.search(r'/Fp(.+?\.pch)', e['command'])
    if 'cmake_pch' in e['file'] and not (m and os.path.exists(m.group(1).strip(chr(34)))) and any(f + '.dir' in e['command'] for f in flt):
        r = subprocess.run(e['command'], cwd=e['directory'], capture_output=True, text=True, errors='replace'); print('pch', r.returncode, (r.stdout + r.stderr)[-300:] if r.returncode else '')
print('to compile', len(todo), flush=True)
def run(t):
    e, obj = t; os.makedirs(os.path.dirname(obj), exist_ok=True)
    c = re.sub(r'(cl\.exe"?)\s', lambda m: m.group(1) + ' ' + os.environ.get('RR_CL', '') + ' ', e['command'], count=1)
    c = c.replace('/fp:strict', os.environ.get('RR_FP', '/fp:strict'))
    r = subprocess.run(c, cwd=e['directory'], capture_output=True, text=True, errors='replace')
    if r.returncode and os.path.exists(obj): os.remove(obj)
    return e['file'], r.returncode, r.stdout + r.stderr
bad = 0
with cf.ThreadPoolExecutor(jobs) as ex:
    for n, (f, c, o) in enumerate(ex.map(run, todo), 1):
        if c:
            bad += 1
            if bad <= 15: print('FAIL', f, '\n'.join(x for x in o.splitlines() if 'error' in x)[:700], flush=True)
        if n % 25 == 0: print(n, 'done', flush=True)
print('failed', bad); sys.exit(bool(bad))
