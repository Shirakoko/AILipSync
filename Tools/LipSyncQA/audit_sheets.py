"""Lay out Taro review frames without revealing the detector's result."""

import argparse
import json
import math
from pathlib import Path

from PIL import Image, ImageDraw


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--work", required=True, type=Path)
    parser.add_argument("--split", choices=("calibration", "holdout", "custom", "synthetic"), required=True)
    args = parser.parse_args()
    checklist = json.loads((args.work / "checklist.json").read_text(encoding="utf-8"))
    entries = [(index, entry) for index, entry in enumerate(checklist, 1) if entry["split"] == args.split]
    captures = args.work / "review_frames"
    output = args.work / "review_sheets"
    output.mkdir(exist_ok=True)
    for offset in range(0, len(entries), 10):
        rows = entries[offset:offset + 10]
        sheet = Image.new("RGB", (1240, 33 + len(rows) * 87), "#171a20")
        draw = ImageDraw.Draw(sheet)
        draw.text((10, 10), "Blind Taro review | One row per phone. Far right: post-onset context only.", fill="white")
        for row, (index, entry) in enumerate(rows):
            lo, hi = entry["window_s"]
            frames = list(range(math.ceil(lo * 60 - 1e-8), math.floor(hi * 60 + 1e-8) + 1))
            if len(frames) > 8:
                frames = [frames[round((len(frames) - 1) * i / 7)] for i in range(8)]
            y = 33 + row * 87
            draw.text((10, y + 5), f"{index:03}   /{entry['phone']}/", fill="white")
            draw.text((10, y + 25), entry["sample_id"][-10:], fill="#b2bcd4")
            draw.text((10, y + 45), f"{entry['event_id']} {entry['start_s']:.3f}s", fill="#b2bcd4")
            context = round((entry["end_s"] + 0.055) * 60)
            for col, frame in enumerate([*frames, context]):
                x = 128 + (col if col < len(frames) else 8) * 122
                path = captures / f"{entry['sample_id']}_{frame:05}.png"
                if path.is_file():
                    with Image.open(path) as image:
                        box = tuple(round(v * dim) for v, dim in zip((.426, .612, .574, .744),
                                                                     (image.width, image.height) * 2))
                        crop = image.crop(box).resize((118, 60), Image.Resampling.LANCZOS)
                    sheet.paste(crop, (x, y))
                else:
                    draw.text((x, y + 20), "unavailable", fill="#da8492")
                draw.text((x, y + 62), f"{frame / 60:.3f}s", fill="#a0cafe" if col < len(frames) else "#ffd27d")
        sheet.save(output / f"{args.split}_{offset // 10 + 1:02}.png")


if __name__ == "__main__":
    main()
