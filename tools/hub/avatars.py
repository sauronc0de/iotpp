#!/usr/bin/env python3
"""Pictures for the hub, scaled down from the originals in assets/img:

  assets/img/<device name>.png        -> web/img/devices/<device name>.png
  assets/img/features/<type>.png      -> web/img/features/<type>.png (Pikachu -> pikachu.png)

Trims transparent margins, fits the picture in a square and saves it at a size
that stays sharp at twice the displayed size. A picture without transparency
gets its plain background (the colour of its corners) removed first.
"""
import pathlib
import sys

from PIL import Image, ImageDraw

SIZE = 96  # Displayed at up to 48 px.
BACKGROUND_TOLERANCE = 40
ENCLOSED_MIN_FRACTION = 0.003  # Enclosed background areas larger than this also go.


def remove_background(image):
    """Make the background transparent: everything of the corners' colour that
    is reachable from them, plus enclosed areas of that colour large enough to
    be background seen through the figure (a loop of a tail). Small areas of
    the same colour (eyes, highlights) are kept."""
    image = image.convert("RGBA")
    width, height = image.size
    background = image.getpixel((0, 0))[:3]
    for corner in ((0, 0), (width - 1, 0), (0, height - 1), (width - 1, height - 1)):
        if image.getpixel(corner)[3] != 0:
            ImageDraw.floodfill(image, corner, (0, 0, 0, 0), thresh=BACKGROUND_TOLERANCE)
    pixels = image.load()
    close = lambda c: c[3] != 0 and sum(abs(a - b) for a, b in zip(c[:3], background)) <= BACKGROUND_TOLERANCE
    seen = set()
    for y in range(height):
        for x in range(width):
            if (x, y) in seen or not close(pixels[x, y]):
                continue
            region, stack = [], [(x, y)]
            seen.add((x, y))
            while stack:
                cx, cy = stack.pop()
                region.append((cx, cy))
                for nx, ny in ((cx + 1, cy), (cx - 1, cy), (cx, cy + 1), (cx, cy - 1)):
                    if 0 <= nx < width and 0 <= ny < height and (nx, ny) not in seen and close(pixels[nx, ny]):
                        seen.add((nx, ny))
                        stack.append((nx, ny))
            if len(region) > ENCLOSED_MIN_FRACTION * width * height:
                for px, py in region:
                    pixels[px, py] = (0, 0, 0, 0)
    return image


def convert(picture, out):
    image = Image.open(picture)
    has_alpha = image.mode in ("RGBA", "LA") or "transparency" in image.info
    image = image.convert("RGBA") if has_alpha else remove_background(image)
    box = image.getchannel("A").getbbox()
    if box:
        image = image.crop(box)
    image.thumbnail((SIZE, SIZE), Image.LANCZOS)
    square = Image.new("RGBA", (SIZE, SIZE), (0, 0, 0, 0))
    square.paste(image, ((SIZE - image.width) // 2, (SIZE - image.height) // 2))
    out.parent.mkdir(parents=True, exist_ok=True)
    square.save(out, optimize=True)
    print(f"{out.relative_to(out.parents[2])}: {out.stat().st_size // 1024 or 1} KB")


def main():
    root = pathlib.Path(__file__).resolve().parents[2]
    source = root / "assets" / "img"
    web = root / "host" / "hub" / "web" / "img"
    jobs = [(p, web / "devices" / p.name) for p in sorted(source.glob("*.png"))]
    jobs += [(p, web / "features" / p.name.lower()) for p in sorted((source / "features").glob("*.png"))]
    if not jobs:
        sys.exit(f"No pictures in {source}")
    for picture, out in jobs:
        convert(picture, out)


if __name__ == "__main__":
    main()
