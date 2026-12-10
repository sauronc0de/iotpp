#!/usr/bin/env python3
"""Device pictures for the hub: assets/img/<device name>.png -> small avatars.

Trims transparent margins, fits the picture in a square and saves it at a
size that stays sharp at twice the displayed size. The hub shows the avatar
whose file name equals the device name.
"""
import pathlib
import sys

from PIL import Image

SIZE = 96  # Displayed at up to 48 px.


def main():
    root = pathlib.Path(__file__).resolve().parents[2]
    source = root / "assets" / "img"
    target = root / "host" / "hub" / "web" / "img" / "devices"
    target.mkdir(parents=True, exist_ok=True)
    pictures = sorted(source.glob("*.png"))
    if not pictures:
        sys.exit(f"No pictures in {source}")
    for picture in pictures:
        image = Image.open(picture).convert("RGBA")
        box = image.getchannel("A").getbbox()
        if box:
            image = image.crop(box)
        image.thumbnail((SIZE, SIZE), Image.LANCZOS)
        square = Image.new("RGBA", (SIZE, SIZE), (0, 0, 0, 0))
        square.paste(image, ((SIZE - image.width) // 2, (SIZE - image.height) // 2))
        out = target / picture.name
        square.save(out, optimize=True)
        print(f"{picture.name}: {out.stat().st_size // 1024 or 1} KB")


if __name__ == "__main__":
    main()
