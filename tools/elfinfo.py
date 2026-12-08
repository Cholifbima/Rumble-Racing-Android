"""Dump ELF header, segments, sections, symbol statistics. usage: python -I tools/elfinfo.py ELF"""
import sys, struct, collections
d = open(sys.argv[1], 'rb').read()
e = struct.unpack_from('<HHIIIIIHHHHHH', d, 16)
print(f'type {e[0]} mach {e[1]} entry {e[3]:#x} phoff {e[4]:#x} shoff {e[5]:#x} flags {e[6]:#x} phnum {e[9]} shnum {e[11]}')
for i in range(e[9]): print('PH', [hex(x) for x in struct.unpack_from('<8I', d, e[4] + i * e[8])])
S = [struct.unpack_from('<10I', d, e[5] + i * e[10]) for i in range(e[11])]
def st(o): return d[o:d.index(b'\0', o)].decode('latin1')
for i, s in enumerate(S): print(f'{i:3} {st(S[e[12]][4] + s[0]):24} type {s[1]:#x} addr {s[3]:#010x} off {s[4]:#x} size {s[5]:#x}')
for s in S:
    if s[1] == 2:
        c = collections.Counter(); t = S[s[6]][4]; ex = collections.defaultdict(list)
        for o in range(s[4], s[4] + s[5], 16):
            n, v, z, inf, oth, sh = struct.unpack_from('<IIIBBH', d, o)
            c[inf & 15] += 1
            if len(ex[inf & 15]) < 12: ex[inf & 15].append((st(t + n), hex(v), z))
        print(dict(c)); [print(k, v) for k, v in ex.items()]
