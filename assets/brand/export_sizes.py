"""Derive multi-size PNGs and ICO from the transparent master."""
from PIL import Image

MASTER = r"D:\Siu\assets\brand\siu-logo-transparent.png"
OUT = r"D:\Siu\assets\brand"

img = Image.open(MASTER).convert("RGBA")
print(f"master size={img.size}")

# PNG sizes
for sz in (128, 256, 512):
    resized = img.resize((sz, sz), Image.LANCZOS)
    p = f"{OUT}\\siu-logo-{sz}.png"
    resized.save(p, "PNG")
    print(f"  -> {p}")

# ICO multi-size
ico_sizes = [16, 24, 32, 48, 64, 128, 256]
ico_imgs = [img.resize((s, s), Image.LANCZOS) for s in ico_sizes]
ico_path = f"{OUT}\\siu.ico"
ico_imgs[0].save(ico_path, format="ICO",
                 sizes=[(s, s) for s in ico_sizes],
                 append_images=ico_imgs[1:])
print(f"  -> {ico_path}  sizes={ico_sizes}")

# VS Code extension icon: 128px
vscode = img.resize((128, 128), Image.LANCZOS)
vscode_path = r"D:\Siu\vscode-siu\icon.png"
vscode.save(vscode_path, "PNG")
print(f"  -> {vscode_path}  128x128")
