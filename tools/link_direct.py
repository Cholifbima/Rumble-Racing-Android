"""Link ps2EntryRunner from CMake's own recipe without NMake re-checking objects. Run inside env.ps1. usage: link_direct.py BUILDDIR"""
import os, sys, subprocess, glob, shutil
d = os.path.join(os.path.abspath(sys.argv[1]), 'ps2xRuntime'); L = open(os.path.join(d, 'CMakeFiles', 'ps2EntryRunner.dir', 'build.make'), encoding='utf-8').read().splitlines()
i = next(i for i, l in enumerate(L) if 'vs_link_exe' in l)
open(os.path.join(d, 'direct.rsp'), 'w', encoding='utf-8').write(L[i + 1].strip())
cmd = 'link.exe /nologo @CMakeFiles/ps2EntryRunner.dir/objects1.rsp @direct.rsp /MANIFEST:EMBED /LTCG /OPT:REF /MAP:ps2EntryRunner.map'
r = subprocess.run(cmd, cwd=d, capture_output=True, text=True, errors='replace')
o = (r.stdout + r.stderr).splitlines(); print('link exit', r.returncode, 'lines', len(o)); print('\n'.join([x for x in o if 'error' in x][:20] or o[-6:]))
if r.returncode == 0:
    for f in glob.glob(os.path.join(d, '..', 'ThirdParty', 'ffmpeg-prefix', 'src', 'ffmpeg_external', 'bin', '*.dll')): shutil.copy(f, d)
sys.exit(r.returncode)
