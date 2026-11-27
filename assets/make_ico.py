from pathlib import Path
from PIL import Image

root = Path(__file__).resolve().parent.parent
src_png = root / "icon.png"
out_ico = Path(__file__).resolve().parent / "app.ico"

img = Image.open(src_png).convert("RGBA")
sizes = [(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)]
img.save(out_ico, format="ICO", sizes=sizes)
print(f"Generated {out_ico} ({out_ico.stat().st_size} bytes)")
