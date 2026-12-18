"""Make YedaCalibrator's icon from the repository logo.

    python assets/make_icon.py      (needs Pillow: pip install pillow)

Crops the logger drawing from img/datalogger_logo.png (the left part, without
the "ClimaLog" text), centres it on a white rounded square, so it shows on
dark and light taskbars alike, and writes next to this script:

    icon.png   1024 x 1024, for the window, the macOS .icns and Linux menus
    icon.ico   16 to 256 px, for the Windows exe

Both outputs are committed; run this again only when the logo changes.
"""
from __future__ import annotations

from pathlib import Path

from PIL import Image, ImageDraw

HERE = Path(__file__).resolve().parent
LOGO = HERE.parent.parent.parent / "img" / "datalogger_logo.png"
SIZE = 1024
ICO_SIZES = [16, 24, 32, 48, 64, 128, 256]

DARK = 128        # a pixel darker than this is part of the drawing
PAPER = 225       # a pixel lighter than this is background
MIN_GAP = 12      # this many blank columns in a row end the device
FILL = 0.80       # share of the tile's height the device takes
RADIUS = 0.18     # corner radius, as a share of the tile
BORDER = 0.012    # outline width, as a share of the tile


def device_box(gray: Image.Image) -> tuple[int, int, int, int]:
    """Bounding box of the drawing's first block of columns: the logger,
    up to the blank gap before the text."""
    w, h = gray.size
    px = gray.load()
    inked = [any(px[x, y] < DARK for y in range(h)) for x in range(w)]
    left = inked.index(True)
    right, blank = left, 0
    for x in range(left, w):
        if inked[x]:
            right, blank = x, 0
        else:
            blank += 1
            if blank >= MIN_GAP:
                break
    rows = [y for y in range(h) if any(px[x, y] < DARK for x in range(left, right + 1))]
    return left, rows[0], right + 1, rows[-1] + 1


def make_icon() -> Image.Image:
    logo = Image.open(LOGO)
    gray = logo.convert("L")
    if "A" in logo.getbands():
        # Transparent pixels count as white
        white = Image.new("L", logo.size, 255)
        gray = Image.composite(gray, white, logo.getchannel("A"))
    device = gray.crop(device_box(gray))

    # Scale the device to FILL of the tile's height (it is taller than wide)
    scale = SIZE * FILL / max(device.size)
    device = device.resize((round(device.width * scale), round(device.height * scale)),
                           Image.Resampling.LANCZOS)

    tile = Image.new("RGBA", (SIZE, SIZE), (0, 0, 0, 0))
    draw = ImageDraw.Draw(tile)
    border = max(1, round(SIZE * BORDER))
    draw.rounded_rectangle((0, 0, SIZE - 1, SIZE - 1), radius=round(SIZE * RADIUS),
                           fill=(255, 255, 255, 255), outline=(200, 200, 200, 255),
                           width=border)

    # Black ink, its darkness as opacity, so the edges stay smooth. The logo
    # has faint near-white noise around the drawing: lighter than PAPER is paper.
    ink = Image.new("RGBA", device.size, (0, 0, 0, 255))
    ink.putalpha(device.point(lambda v: 0 if v >= PAPER else round(255 * (PAPER - v) / PAPER)))
    tile.alpha_composite(ink, ((SIZE - device.width) // 2, (SIZE - device.height) // 2))
    return tile


def main() -> None:
    icon = make_icon()
    icon.save(HERE / "icon.png")
    icon.save(HERE / "icon.ico", sizes=[(s, s) for s in ICO_SIZES])
    print(f"Wrote {HERE / 'icon.png'} and {HERE / 'icon.ico'}")


if __name__ == "__main__":
    main()
