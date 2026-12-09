"""Bundle a packed disc folder (made by tools/rrpack.py) into one .rrpk file the phone installs without packing again.
usage: python -I tools/rrpk.py toolchain/packed/disc "OUT.rrpk" [MENUDIR]
MENUDIR: the wide menu pictures (tools/widebg.py output, with index.bin and font.sfn); stored as "@menu/NAME", installed beside the disc folder.
Format: "RRPA1\\0\\0\\0", u32 count, then per file: u16 name length, name (UTF-8, '/' separated), u64 size; then the files' bytes in order.
Only for your own disc: the result holds the game's data."""
import os, struct, sys


def main(src, out, menu=None):
    files = []
    for d, ds, fs in os.walk(src):
        ds.sort()
        for f in sorted(fs):
            p = os.path.join(d, f)
            files.append((os.path.relpath(p, src).replace(os.sep, '/'), p, os.path.getsize(p)))
    if menu:
        for f in sorted(os.listdir(menu)):
            p = os.path.join(menu, f)
            if os.path.isfile(p):
                files.append(('@menu/' + f, p, os.path.getsize(p)))
    names = {n for n, _, _ in files}
    assert 'SLUS_201.74' in names, 'not a Rumble Racing disc folder'
    with open(out + '.part', 'wb') as o:
        o.write(b'RRPA1\0\0\0' + struct.pack('<I', len(files)))
        for n, _, size in files:
            b = n.encode()
            o.write(struct.pack('<H', len(b)) + b + struct.pack('<Q', size))
        for _, p, _ in files:
            with open(p, 'rb') as i:
                while chunk := i.read(1 << 20):
                    o.write(chunk)
    os.replace(out + '.part', out)
    print('%d files, %.1f MB -> %s' % (len(files), os.path.getsize(out) / 1e6, out))


if __name__ == '__main__':
    main(*sys.argv[1:4])
