"""Split raw string literals longer than MSVC's 16380-byte limit at line ends (content unchanged). usage: split_raw.py FILE..."""
import re, sys
for p in sys.argv[1:]:
    s = open(p, encoding='utf-8', newline='').read(); n = 0
    def f(m):
        global n
        d, b = m.group(1), m.group(2)
        if len(b.encode()) < 15000: return m.group(0)
        parts, cur = [], ''
        for l in b.splitlines(True):
            if len((cur + l).encode()) > 14000: parts.append(cur); cur = ''
            cur += l
        parts.append(cur); assert ''.join(parts) == b; n += 1
        print(p.split('/')[-1], 'literal', len(b), '->', len(parts))
        return '\n'.join(f'R"{d}({x}){d}"' for x in parts)
    t = re.sub(r'R"([A-Za-z_0-9]*)\((.*?)\)\1"', f, s, flags=re.S)
    if t != s: open(p, 'w', encoding='utf-8', newline='').write(t)
