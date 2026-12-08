"""Freeze the game window's message loop (as dragging does) for 12 s during an AI race; the race must go on afterwards. usage: python -I tools/dragtest.py"""
import subprocess, sys, time, ctypes, os
from ctypes import wintypes as w
u = ctypes.windll.user32; R = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
p = subprocess.Popen([sys.executable, '-I', R + '/tools/stutter.py', 'drag', '60'], stdout=open(R + '/toolchain/st6.txt', 'w'), stderr=subprocess.STDOUT)
time.sleep(25); hs = []
pid = int(subprocess.run(['tasklist', '/fi', 'imagename eq ps2EntryRunner.exe', '/fo', 'csv', '/nh'], capture_output=True, text=True).stdout.split('","')[1])
@ctypes.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)
def cb(h, _):
    q = w.DWORD(); u.GetWindowThreadProcessId(h, ctypes.byref(q))
    if q.value == pid and u.IsWindowVisible(h): hs.append(h)
    return True
u.EnumWindows(cb, 0); u.PostMessageW(hs[0], 0x112, 0xF010, 0); time.sleep(12); u.PostMessageW(hs[0], 0x1f, 0, 0); p.wait()
