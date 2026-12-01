"""
Keep only S (mid-green) and iu (light mint) pixels, everything else transparent.
This avoids color-key threshold issues with gradient background.
"""
from PIL import Image

SRC = r"C:\Users\huiyi.DESKTOP-3OU8IE0\AppData\Local\Doubao\User Data\ClipboardTemp\b315cbcb-7791-4021-83ef-b7b212616f30.png"
DST = r"D:\Siu\assets\brand\siu-logo-transparent.png"

img = Image.open(SRC).convert("RGBA")
px = img.load()
w, h = img.size

def keep_pixel(r, g, b):
    # S body: ~(50,109,87) mid forest green
    if (35 <= r <= 75 and 90 <= g <= 135 and 65 <= b <= 110):
        return True
    # iu glyph: ~(119,190,160) light mint
    if (95 <= r <= 160 and 165 <= g <= 215 and 135 <= b <= 190):
        return True
    return False

for y in range(h):
    for x in range(w):
        r, g, b, a = px[x, y]
        if not keep_pixel(r, g, b):
            px[x, y] = (r, g, b, 0)

img.save(DST, "PNG")
print(f"saved {DST}  size={img.size}")
