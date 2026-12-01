"""
Siu logo renderer — direct Pillow drawing (no cairosvg needed).
Geometry mirrors siu-logo.svg exactly:
  - 1024x1024 canvas, squircle rx=230
  - S polygon (stroke-width 100 on centerline)
  - vermilion entry dot at (232,232) r=56
Outputs color / mono-black / mono-white variants at multiple sizes + .ico
"""
import os
from PIL import Image, ImageDraw

BRAND_DIR = r"D:\Siu\assets\brand"
VSCODE_DIR = r"D:\Siu\vscode-siu"

INK     = (20, 20, 20, 255)     # #141414 深墨
PAPER   = (244, 240, 230, 255)  # #F4F0E6 纸白
VERMIL = (200, 64, 47, 255)    # #C8402F 朱红
TRANSP = (0, 0, 0, 0)

# S polygon outer contour (1024 canvas), clockwise.
# 顶横左端缩进(x=292, 让朱红点自然接入), 底横右端收短(x=750 而非842),
# 这样三横错位才像 S, 不是 E/三.
S_POLY = [
    (292, 182),   # 顶横上沿左
    (792, 182),   # 顶横上沿右
    (842, 182),   # 右上外角
    (842, 562),   # 右竖右沿下
    (182, 562),   # 中间横下沿左
    (182, 842),   # 左竖左沿下
    (750, 842),   # 底横下沿右(缩短)
    (750, 742),   # 底横右端上
    (282, 742),   # 底横上沿左
    (282, 462),   # 左竖右沿上
    (842, 462),   # 中间横上沿右
    (842, 282),   # 右竖左沿上
    (292, 282),   # 顶横下沿左
]
DOT_CENTER = (232, 232)
DOT_R = 56
RADIUS = 230  # squircle corner radius

def render(size, fg, bg, dot, with_bg_squircle):
    """
    size: output px
    fg: S stroke color (RGBA)
    bg: squircle fill color (RGBA) or TRANSP
    dot: entry dot color (RGBA)
    with_bg_squircle: if True draw rounded-rect bg; else transparent canvas
    """
    s = size / 1024.0
    img = Image.new("RGBA", (size, size), TRANSP)
    d = ImageDraw.Draw(img)

    # squircle background
    if with_bg_squircle:
        d.rounded_rectangle([0, 0, size-1, size-1],
                            radius=int(RADIUS * s), fill=bg)

    # S polygon
    poly = [(x * s, y * s) for (x, y) in S_POLY]
    d.polygon(poly, fill=fg)

    # vermilion entry dot
    cx, cy = DOT_CENTER
    r = DOT_R
    d.ellipse([(cx-r)*s, (cy-r)*s, (cx+r)*s, (cy+r)*s], fill=dot)
    return img

def save_png(img, path):
    img.save(path, "PNG")
    print(f"  -> {path}  {img.size[0]}x{img.size[1]}")

def main():
    os.makedirs(BRAND_DIR, exist_ok=True)

    # ---- Color variant (squircle bg) ----
    print("Color variant (squircle bg):")
    for sz in (128, 256, 512):
        img = render(sz, fg=PAPER, bg=INK, dot=VERMIL, with_bg_squircle=True)
        save_png(img, os.path.join(BRAND_DIR, f"siu-color-{sz}.png"))

    # ---- Mono black (transparent bg, black S + dot) ----
    print("Mono black (transparent):")
    for sz in (128, 256, 512):
        img = render(sz, fg=INK, bg=TRANSP, dot=INK, with_bg_squircle=False)
        save_png(img, os.path.join(BRAND_DIR, f"siu-mono-black-{sz}.png"))

    # ---- Mono white (transparent bg, white S + dot) ----
    print("Mono white (transparent):")
    for sz in (128, 256, 512):
        img = render(sz, fg=PAPER, bg=TRANSP, dot=VERMIL, with_bg_squircle=False)
        # white variant should keep the vermilion dot for brand recognition
        save_png(img, os.path.join(BRAND_DIR, f"siu-mono-white-{sz}.png"))

    # ---- ICO (multi-size) for PE / window icon ----
    print("ICO:")
    ico_sizes = [16, 24, 32, 48, 64, 128, 256]
    ico_images = [render(s, fg=PAPER, bg=INK, dot=VERMIL, with_bg_squircle=True)
                  for s in ico_sizes]
    ico_path = os.path.join(BRAND_DIR, "siu.ico")
    ico_images[0].save(ico_path, format="ICO", sizes=[(s, s) for s in ico_sizes],
                       append_images=ico_images[1:])
    print(f"  -> {ico_path}  sizes={ico_sizes}")

    # ---- VS Code extension icon: 128px color ----
    print("VS Code extension:")
    vscode_img = render(128, fg=PAPER, bg=INK, dot=VERMIL, with_bg_squircle=True)
    vscode_path = os.path.join(VSCODE_DIR, "icon.png")
    vscode_img.save(vscode_path, "PNG")
    print(f"  -> {vscode_path}  128x128")

if __name__ == "__main__":
    main()
