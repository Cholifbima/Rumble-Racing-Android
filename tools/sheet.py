"""Contact sheet. usage: python -I tools/sheet.py OUT COLS IMG..."""
import sys
from PIL import Image, ImageDraw
out, n, fs = sys.argv[1], int(sys.argv[2]), sys.argv[3:]
W, H = 400, 250; s = Image.new('RGB', (W * n, (H + 14) * ((len(fs) + n - 1) // n)))
d = ImageDraw.Draw(s)
for i, f in enumerate(fs):
    x, y = i % n * W, i // n * (H + 14); s.paste(Image.open(f).convert('RGB').resize((W - 4, H)), (x, y + 14)); d.text((x + 2, y + 1), f.split('/')[-1], fill='yellow')
s.save(out)
