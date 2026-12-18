#!/usr/bin/env python3
"""Draw the app icon (three linked nodes) and write it to src-tauri/icons/source.png.
Then run `cargo tauri icon src-tauri/icons/source.png` from app/ to make every size."""
from pathlib import Path
from PIL import Image, ImageDraw

N = 1024
img = Image.new("RGBA", (N, N), (0, 0, 0, 0))
d = ImageDraw.Draw(img)
d.rounded_rectangle((40, 40, N - 40, N - 40), radius=200, fill=(22, 52, 74, 255))
pts = [(300, 690), (512, 330), (724, 690)]
for a in range(3):
    for b in range(a + 1, 3):
        d.line([pts[a], pts[b]], fill=(140, 200, 230, 255), width=36)
for x, y in pts:
    d.ellipse((x - 92, y - 92, x + 92, y + 92), fill=(250, 190, 70, 255))
out = Path(__file__).resolve().parent.parent / "src-tauri" / "icons" / "source.png"
img.save(out)
print(out)
