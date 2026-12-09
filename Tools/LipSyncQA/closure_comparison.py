"""Assemble actual UE closure captures into one same-frame comparison image."""
from __future__ import annotations

import argparse
import os
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont, ImageOps

from lipsync_qa import get_json


def comparison_plan(work: Path):
    report = "closure_summary.json" if (work / "closure_summary.json").is_file() else "closure_apply_summary.json"
    summary = get_json(work / report)
    receipt = get_json(work / "closure_preview_result.json")["samples"]
    samples = summary["comparison_frames"]
    if (summary["status"] not in ("trial_complete", "applied") or not samples
            or {row["sample_id"] for row in samples} != set(receipt)
            or any(not row.get("non_target_curves_unchanged") or "error" in row for row in receipt.values())):
        raise ValueError("The fit and UE preview receipt do not agree.")
    return samples


def compose(work: Path, output: Path, crop: tuple[float, float, float, float], font_path: Path) -> None:
    samples = comparison_plan(work)
    variants = (("original", "Claire 原版", "#D9E9F2"),
                ("script", "人工修正", "#C6DAFF"),
                ("model", "模型修正", "#9BE6D4"))
    phases = (("closure", "闭唇帧"), ("release", "窗外对照帧"))
    if not (0 <= crop[0] < crop[2] <= 1 and 0 <= crop[1] < crop[3] <= 1):
        raise ValueError("The crop must be one normalized box used by all panels.")

    tile_w, tile_h, gutter = 216, 112, 8
    margin, label_w, header, phase_header, phase_gap = 16, 110, 92, 34, 14
    grid_w = len(samples) * (tile_w + gutter) - gutter
    grid_h = len(variants) * (tile_h + gutter) - gutter
    phase_h = phase_header + grid_h
    panel_x = margin + label_w
    canvas_w = panel_x + grid_w + margin
    canvas_h = header + len(phases) * phase_h + (len(phases) - 1) * phase_gap + margin
    canvas = Image.new("RGB", (canvas_w, canvas_h), "#101820")
    draw = ImageDraw.Draw(canvas)
    title = ImageFont.load_default(size=22)
    label_font = ImageFont.truetype(str(font_path), 16)
    sample_font = ImageFont.truetype(str(font_path), 19)
    small = ImageFont.load_default(size=12)
    draw.text((margin, 14), "Taro | Mandarin lip-closure trial", font=title, fill="#F2F6F8")
    draw.text((margin, 43), "UE 5.5 frame captures  /  matched camera and timeline", font=small, fill="#ACB9C5")
    for col, item in enumerate(samples):
        center = panel_x + col * (tile_w + gutter) + tile_w // 2
        word = item.get("word") or f"#{col + 1}"
        draw.text((center, 76), f'{word}  /{item["phone"]}/',
                  font=sample_font, fill="#83D1E4", anchor="mm")

    for index, (phase, caption) in enumerate(phases):
        top = header + index * (phase_h + phase_gap)
        grid_y = top + phase_header
        draw.rounded_rectangle((margin, top, canvas_w - margin - 1, top + 27), radius=5, fill="#1D2C38")
        draw.text((margin + 8, top + 14), caption, font=label_font, fill="#F2F6F8", anchor="lm")
        for row, (_, heading, color) in enumerate(variants):
            y = grid_y + row * (tile_h + gutter)
            draw.text((margin + 8, y + tile_h // 2), heading, font=label_font, fill=color, anchor="lm")

        for col, item in enumerate(samples):
            x = panel_x + col * (tile_w + gutter)
            center = x + tile_w // 2
            frame = item[phase]
            if frame is None:
                draw.rectangle((x, grid_y, x + tile_w - 1, grid_y + grid_h - 1), fill="#17232D")
                draw.text((center, grid_y + grid_h // 2), "无独立对照帧",
                          font=label_font, fill="#ACB9C5", anchor="mm")
                continue
            draw.text((center, top + 14), f'{frame / item["fps"]:.3f} s',
                      font=small, fill="#D9E9F2", anchor="mm")
            sample_id = item["sample_id"]
            for row, (variant, _, _) in enumerate(variants):
                path = work / "closure_frames" / f"{sample_id}_{variant}_{frame:05}.png"
                with Image.open(path) as source:
                    width, height = source.size
                    box = tuple(round(x*d) for x, d in zip(crop, (width, height, width, height)))
                    panel = source.convert("RGB").crop(box)
                    if not panel.getbbox():
                        raise ValueError(f"Blank UE capture: {path.name}")
                    resized = ImageOps.fit(panel, (tile_w, tile_h), method=Image.Resampling.LANCZOS)
                    canvas.paste(resized, (x, grid_y + row * (tile_h + gutter)))
    output.parent.mkdir(parents=True, exist_ok=True)
    canvas.save(output, optimize=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--font", type=Path, default=Path(os.environ.get("WINDIR", "C:/Windows")) / "Fonts/msyh.ttc")
    parser.add_argument("--crop", type=float, nargs=4, default=(0.37, 0.49, 0.63, 0.80),
                        metavar=("LEFT", "TOP", "RIGHT", "BOTTOM"))
    args = parser.parse_args()
    compose(args.work, args.output, tuple(args.crop), args.font)
