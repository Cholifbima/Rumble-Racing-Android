"""Compact project queries (read this instead of opening the big CSVs).
python -I tools/q.py f ADDR      function card: row, callers, callees, globals
python -I tools/q.py top GOAL [N]  largest-fan-in todo functions of a goal (G05...)
python -I tools/q.py s TEXT      strings and who uses them
python -I tools/q.py a TEXT      assets by name or type
python -I tools/q.py stat        progress per goal"""
import sys, os, csv, collections
R = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 're')
def L(n): return list(csv.DictReader(open(os.path.join(R, n + '.csv'), encoding='utf-8')))
def main(v):
    if len(v) < 1 or (v[0] != 'stat' and len(v) < 2): print(__doc__); return
    c = v[0]
    if c == 'f':
        x = int(v[1], 16); F = L('functions')
        r = next((r for r in F if int(r['addr'], 16) <= x < int(r['addr'], 16) + int(r['size'])), None)
        if not r: print('no function'); return
        a = r['addr']; print(' '.join(f'{k}={z}' for k, z in r.items() if z not in ('', '0')))
        C = L('calls'); print('callers', *[q['caller'] for q in C if q['callee'] == a][:30]); print('callees', *[q['callee'] for q in C if q['caller'] == a][:60])
        print('globals(first users only)', *[g['addr'] for g in L('globals') if a[2:].lstrip('0') in g['first_users'].split()][:40])
    elif c == 'top':
        t = sorted((r for r in L('functions') if r['goal'] == v[1].upper() and r['status'] == 'todo'), key=lambda r: -int(r['callers']))
        for r in t[:int(v[2]) if len(v) > 2 else 15]: print(r['addr'], r['size'], r['class'], 'callers', r['callers'], r['module'], r['hw'], r['strings'][:50])
    elif c == 's':
        for r in L('strings'):
            if v[1].lower() in r['text'].lower(): print(r['addr'], repr(r['text'][:90]), r['users'])
    elif c == 'a':
        h = [r for r in L('asset_names') if v[1].lower() in r['name'].lower() or v[1] == r['type'].strip()]
        for r in h[:25]: print(*r.values())
        print(len(h), 'total (max 25 shown)')
    elif c == 'stat':
        g = collections.defaultdict(collections.Counter)
        for r in L('functions'): g[r['goal']][r['status']] += 1
        for k in sorted(g): print(k, dict(g[k]))
main(sys.argv[1:])
