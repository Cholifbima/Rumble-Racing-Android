"""Inventory of chunks and named resources. usage: python -I tools/assets.py DISCDIR OUTDIR"""
import sys, os, struct, csv, collections, re
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from chunks import walk
disc, out = sys.argv[1:3]
rows, files = [], []
for r, _, fs in os.walk(disc):
    for f in sorted(fs):
        fn = os.path.join(r, f); rel = os.path.relpath(fn, disc).replace('\\', '/')
        if not f.endswith(('.TRK', '.AV', '.AV2', '.FLM', '.PS2')): continue
        d = open(fn, 'rb').read(); c = collections.Counter(); res = collections.Counter(); ok = 'ok'; cur = None; buf = b''; sect = -1
        def flush():
            if cur == 'RLst' and len(buf) >= 4:
                n, = struct.unpack_from('<I', buf)
                for i in range(n):
                    e = buf[4 + i * 32:36 + i * 32]
                    if len(e) < 32: break
                    rows.append((rel, sect, e[:4][::-1].decode('latin1'), struct.unpack_from('<I', e, 4)[0], e[8:].split(b'\0')[0].decode('latin1')))
        for p, t, n in walk(d):
            if t == b'!BAD': ok = f'bad@{p:#x}'; break
            k = t.decode()
            if k == 'CTRL': sect += 1
            if k == 'SHOC':
                s = d[p + 16:p + 20][::-1].decode('latin1'); k += '/' + s
                if s == 'SHDR':
                    flush(); buf = b''; cur = d[p + 24:p + 28][::-1].decode('latin1'); res[cur] += 1
                elif s == 'SDAT': buf += d[p + 20:p + n]
            c[k] += 1
        flush()
        files.append((rel, len(d), ok, ' '.join(f'{k}={v}' for k, v in sorted(c.items())), ' '.join(f'{k}={v}' for k, v in sorted(res.items()))))
for name, hdr, rr in (('asset_files.csv', ('file', 'size', 'walk', 'chunks', 'resources'), files), ('asset_names.csv', ('file', 'section', 'type', 'index', 'name'), rows)):
    w = csv.writer(open(os.path.join(out, name), 'w', newline='', encoding='utf-8')); w.writerow(hdr); w.writerows(rr)
for x in files: print(*x, sep=' | ')
print(len(rows), collections.Counter(x[2] for x in rows))
act = collections.defaultdict(collections.Counter)
for x in rows:
    m = re.search(r'(\d+)_([^.]+)$', x[4]) if x[2] == 'Cact' else None
    m = re.search(r'\.(\d+)_([^.]+)$', x[4]) or m if m else None
    if m: act[int(m[1])][m[2]] += 1
w = csv.writer(open(os.path.join(out, 'actors.csv'), 'w', newline='', encoding='utf-8')); w.writerow(('type_id', 'instances', 'names'))
for k, v in sorted(act.items()): w.writerow((k, sum(v.values()), ' '.join(f'{n}:{c}' for n, c in v.most_common())))
