"""Draw the status map of the README. usage: python -I tools/statusmap.py FUNCTIONS.csv HARDWARE.csv OUT_DIR
FUNCTIONS.csv comes from tools/sdkmap.py; HARDWARE.csv is written by hand (part,group,weight,state,how)."""
import collections, csv, math, os, sys
from xml.sax.saxutils import escape
F, H, OUT = sys.argv[1:4]; fn = list(csv.DictReader(open(F, encoding='utf-8'))); hw = list(csv.DictReader(open(H, encoding='utf-8')))
LIB = {'sdk-kernel-sif': 'libkernel, SIF', 'sdk-libc-libm': 'C library, math (GCC)', 'sdk-mpeg-ipu': 'libmpeg, libipu', 'sdk-libcdvd': 'libcdvd', 'sdk-libmc': 'libmc', 'sdk-libpad': 'libpad', 'sdk-libgraph': 'libgraph'}
ORDER = ['ours', 'not_needed', 'translated', 'partial', 'unused']
THEME = {
    'dark': dict(bg='#0d1117', text='#f0f6fc', soft='#9198a1', line='#3d444d', tag='#0d1117', ours='#2ea043', not_needed='#1b6e2e', translated='#316dca', partial='#d29922', unused='#3d444d', on='#ffffff', onp='#0d1117'),
    'light': dict(bg='#ffffff', text='#1f2328', soft='#59636e', line='#d1d9e0', tag='#ffffff', ours='#2da44e', not_needed='#8fd6a3', translated='#4a8fe7', partial='#e3a008', unused='#d1d9e0', on='#ffffff', onp='#1f2328')}
def squares(items, x, y, w, h):
    """squarified treemap: [(key, weight)] -> {key: (x, y, w, h)}"""
    items = sorted(items, key=lambda i: -i[1]); total = sum(i[1] for i in items); out = {}; k = w * h / total; row = []
    def worst(r, side): s = sum(i[1] for i in r) * k; return max(max(side * side * i[1] * k / (s * s), s * s / (side * side * i[1] * k)) for i in r)
    def lay(r):
        nonlocal x, y, w, h
        s = sum(i[1] for i in r) * k
        if w >= h:
            d = s / h; a = y
            for key, v in r: out[key] = (x, a, d, v * k / d); a += v * k / d
            x += d; w -= d
        else:
            d = s / w; a = x
            for key, v in r: out[key] = (a, y, v * k / d, d); a += v * k / d
            y += d; h -= d
    for it in items:
        side = min(w, h)
        if row and worst(row + [it], side) > worst(row, side): lay(row); row = []
        row.append(it)
    if row: lay(row)
    return out
c = collections.Counter(r['state'] for r in fn); used = len(fn) - c['unused']; mine = c['ours'] + c['not_needed']; pct = 100 * mine / used; good = sum(r['state'] != 'partial' for r in hw)
for theme, T in THEME.items():
    o = []; W, HH = 1000, 470; top, bottom = 92, 372; a = o.append
    text = lambda x, y, s, size=13, fill='text', anchor='start', weight=400: a(f'<text x="{x:.1f}" y="{y:.1f}" font-size="{size}" fill="{T.get(fill, fill)}" text-anchor="{anchor}" font-weight="{weight}">{escape(s)}</text>')
    a(f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {W} {HH}" width="{W}" height="{HH}" role="img" font-family="-apple-system,BlinkMacSystemFont,\'Segoe UI\',\'Noto Sans\',Helvetica,Arial,sans-serif">')
    a(f'<title>PS2 library functions the game uses: {pct:.0f}% replaced by our own code ({mine} of {used}), the rest is the original code compiled for the phone</title><rect width="{W}" height="{HH}" rx="8" fill="{T["bg"]}"/>')
    def badge(x, label, value, color):
        w1, w2 = 18 + 7.0 * len(label), 18 + 7.6 * len(value)
        a(f'<rect x="{x}" y="12" width="{w1 + w2:.1f}" height="24" rx="4" fill="{T["line"] if theme == "dark" else "#59636e"}"/><path d="M{x + w1:.1f} 12h{w2 - 4:.1f}a4 4 0 0 1 4 4v16a4 4 0 0 1 -4 4h-{w2 - 4:.1f}z" fill="{T[color]}"/>')
        text(x + w1 / 2, 28.5, label, 12.5, '#ffffff', 'middle'); text(x + w1 + w2 / 2, 28.5, value, 12.5, '#ffffff', 'middle', 600); return x + w1 + w2 + 10
    x = badge(20, 'libraries rewritten', f'{pct:.0f}%', 'ours'); x = badge(x, 'compiled for ARM64', f'{100 - pct:.0f}%', 'translated'); x = badge(x, 'emulated', '0%', 'unused' if theme == 'dark' else 'translated')
    text(20, 64, f'PS2 libraries: {mine} of the {used} functions in use are replaced', 15, weight=600); text(20, 82, f'one square = one function; {c["unused"]} more are on the disc but never called', 11.5, 'soft')
    text(560, 64, f'PS2 hardware: {good} of {len(hw)} parts work on most phones', 15, weight=600); text(560, 82, 'sizes are only for reading, not a measure', 11.5, 'soft')
    by = collections.defaultdict(list)
    for r in fn: by[r['library']].append(r)
    for lib, (x, y, w, h) in squares([(k, len(v)) for k, v in by.items()], 20, top, 520, bottom - top).items():
        x, y, w, h = x + 1.5, y + 1.5, w - 3, h - 3; rows = sorted(by[lib], key=lambda r: ORDER.index(r['state'])); n = len(rows); head = 17; s = 30.0
        while int(w / s) * int((h - head) / s) < n: s -= 0.05
        cols = int(w / s); sx = w / cols; sy = (h - head) / math.ceil(n / cols); sy = min(sy, sx * 1.35)
        u = [r for r in rows if r['state'] != 'unused']; m = sum(r['state'] in ('ours', 'not_needed') for r in u); lab = LIB[lib]; p = f'{100 * m / len(u):.0f}%'
        text(x + 1, y + 12.5, lab, 11.5, weight=600)
        if w > 7 * len(lab) + 34: text(x + w - 1, y + 12.5, p, 11.5, 'soft', 'end')
        for st in ORDER:
            d = ''.join(f'M{x + i % cols * sx:.1f} {y + head + i // cols * sy:.1f}h{sx - 1.3:.1f}v{sy - 1.3:.1f}h-{sx - 1.3:.1f}z' for i, r in enumerate(rows) if r['state'] == st)
            if d: a(f'<path fill="{T[st]}" d="{d}"/>')
    g = collections.defaultdict(list)
    for r in hw: g[r['group']].append(r)
    for name, (x, y, w, h) in squares([(k, sum(float(r['weight']) for r in v)) for k, v in g.items()], 560, top, 420, bottom - top).items():
        text(x + 3, y + 14, name, 11.5, weight=600)
        for part, (px, py, pw, ph) in squares([(r['part'], float(r['weight'])) for r in g[name]], x + 1.5, y + 18.5, w - 3, h - 20).items():
            st = next(r['state'] for r in g[name] if r['part'] == part); a(f'<rect x="{px + .7:.1f}" y="{py + .7:.1f}" width="{pw - 1.4:.1f}" height="{ph - 1.4:.1f}" fill="{T[st]}"/>')
            text(px + pw / 2, py + ph / 2 + 4.5, part, min(13, pw / (0.62 * len(part))), T['onp'] if st == 'partial' else T['on'], 'middle', 500)
    x = 20; y = 400
    for st, label in (('ours', 'Our own code'), ('not_needed', 'No longer needed (behind our code)'), ('translated', 'Original code, compiled for the phone'), ('partial', 'Ours, open problems'), ('unused', 'Never called')):
        a(f'<rect x="{x}" y="{y - 11}" width="13" height="13" rx="2" fill="{T[st]}"/>'); text(x + 19, y, label, 12.5, 'soft'); x += 19 + 6.35 * len(label) + 22
    text(20, 428, 'None of the main CPU\'s code is emulated. Rewritten: our code does the job. Compiled: the original library code, translated to C++ ahead of time.', 11.5, 'soft')
    text(20, 446, 'Percentages count functions in use only. From tools/sdkmap.py on SLUS_201.74; borders between libraries are our reading, the game has no symbols.', 11.5, 'soft')
    a('</svg>'); open(os.path.join(OUT, f'status-{theme}.svg'), 'w', encoding='utf-8', newline='\n').write('\n'.join(o))
print(f'{mine}/{used} = {pct:.1f}%', dict(c))
