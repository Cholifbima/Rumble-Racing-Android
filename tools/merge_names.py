"""Merge names from re/ghidra_functions.csv into re/names.csv (existing rows win). usage: python -I tools/merge_names.py"""
import csv, os, re
R = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 're')
L = lambda n: list(csv.DictReader(open(os.path.join(R, n), encoding='utf-8')))
N = {int(r['addr'], 16): r for r in L('names.csv')}; G = {int(r['Start'], 16): r for r in L('ghidra_functions.csv')}; F = {int(r['addr'], 16): r for r in L('functions.csv')}
new = 0
for a, r in G.items():
    n = r['Name']
    if a in N or re.match(r'(thunk_)?(FUN|LAB|SUB)_|entry$', n): continue
    N[a] = dict(addr=f'0x{a:08x}', name=n, status='named' if n.startswith(('sce', '_sce')) else 'identified', evidence='Ghidra + skrip Ehren1337'); new += 1
with open(os.path.join(R, 'names.csv'), 'w', newline='', encoding='utf-8') as f:
    w = csv.DictWriter(f, ['addr', 'name', 'status', 'evidence']); w.writeheader(); w.writerows(N[a] for a in sorted(N))
print('new names', new, 'total', len(N)); print('ghidra', len(G), 'ours', len(F), 'same start', len(G.keys() & F.keys()), 'only ghidra', len(G.keys() - F.keys()), 'only ours', len(F.keys() - G.keys()))
print('names without our function', [hex(a) for a in N if a not in F][:20])
inside = [a for a in F.keys() - G.keys() if any(s < a < int(r['End'], 16) for s, r in G.items())]; print('only-ours that fall inside a ghidra function', len(inside))
