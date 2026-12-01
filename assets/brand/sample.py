from PIL import Image
img = Image.open(r"C:\Users\huiyi.DESKTOP-3OU8IE0\AppData\Local\Doubao\User Data\ClipboardTemp\b315cbcb-7791-4021-83ef-b7b212616f30.png").convert("RGB")
# sample various points
points = {
    "bg_corner": (100, 100),
    "bg_center_top": (1024, 200),
    "S_top_bar": (1000, 400),
    "S_left": (500, 600),
    "S_bottom_bar": (800, 1500),
    "iu_dot": (870, 580),
    "iu_stem": (830, 850),
    "iu_u": (1050, 950),
}
for name, (x, y) in points.items():
    print(f"{name:20s} ({x},{y}) -> {img.getpixel((x,y))}")
