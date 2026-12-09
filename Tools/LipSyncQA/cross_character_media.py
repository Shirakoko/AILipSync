"""Compose a same-frame contact sheet and a synchronized Taro/Ada video from UE captures."""

import argparse
from functools import lru_cache
import hashlib
import json
import os
from pathlib import Path
import subprocess

from imageio_ffmpeg import get_ffmpeg_exe
from PIL import Image, ImageDraw, ImageFont


PAPER = "#111923"
TEXT = "#f1f5f9"
MUTED = "#b9c8da"
ACCENTS = ("#6ad4cb", "#e8aa8d")
GAP = 12
HEADER = 40


@lru_cache
def font(size, bold=False):
    candidate = Path(os.environ.get("WINDIR", "C:/Windows")) / "Fonts" / ("segoeuib.ttf" if bold else "segoeui.ttf")
    return ImageFont.truetype(str(candidate), size) if candidate.is_file() else ImageFont.load_default(size=size)


def compose(frame_dir, names, frame, source_fps, caption=""):
    images = []
    for name in names:
        with Image.open(frame_dir / f"{name}_{frame:05}.png") as source:
            images.append(source.convert("RGB"))
    w, h = images[0].size
    if any(image.size != (w, h) for image in images):
        raise ValueError("Character renders must have the same resolution.")
    canvas = Image.new("RGB", (2 * w + 3 * GAP, h + HEADER + GAP), PAPER)
    draw = ImageDraw.Draw(canvas)
    for index, (name, image) in enumerate(zip(names, images, strict=True)):
        x = GAP + index * (w + GAP)
        draw.rounded_rectangle((x, 12, x + 4, 28), radius=2, fill=ACCENTS[index])
        draw.text((x + 13, 7), name.capitalize(), font=font(20, True), fill=TEXT)
        draw.text((x + w - 1, 9), f"{caption}{frame / source_fps:0.2f} s",
                  font=font(17), fill=MUTED, anchor="rt")
        canvas.paste(image, (x, HEADER))
    return canvas


def gallery_pairs(work, manifest, extra_count):
    low, peak = manifest["comparison_frames"]
    groups = [[(low, "Low jaw opening"), (peak, "Peak jaw opening")]]
    if not extra_count:
        return groups
    source = json.loads((work / "curves.json").read_bytes())
    indices = {name: i for i, name in enumerate(source["channels"])}
    features = (
        ("Lip funnel", ("mouthFunnel",)),
        ("Lip pucker", ("mouthPucker",)),
        ("Lip stretch", ("mouthStretchLeft", "mouthStretchRight")),
        ("Lip press", ("mouthPressLeft", "mouthPressRight")),
    )
    chosen = [low, peak]
    for i, (caption, channels) in enumerate(features[:extra_count * 2]):
        candidates = [f for f in manifest["frames"] if all(abs(f - prior) >= 18 for prior in chosen)]
        if not candidates:
            raise ValueError("The clip is too short to select distinct gallery frames.")
        frame = max(candidates, key=lambda f: sum(source["frames"][f][indices[c]] for c in channels))
        chosen.append(frame)
        if i % 2 == 0:
            groups.append([])
        groups[-1].append((frame, caption))
    return groups


def build(work, image, video, extra_stills=(), wide_still=None):
    frame_dir = work / "frames"
    manifest = json.loads((frame_dir / "manifest.json").read_text(encoding="utf-8"))
    fps = manifest["video_fps"]
    src_fps = manifest["source_fps"]
    frames = manifest["frames"]
    audio = work / "input.wav"
    report = json.loads((work / "review.qa.json").read_text(encoding="utf-8"))
    if (fps != 30 or src_fps != 60 or not frames or frames != list(range(0, len(frames) * 2, 2))
            or hashlib.md5(audio.read_bytes()).hexdigest() != report["audio_md5"].lower()
            or manifest["curve_md5"].lower() != report["curve_md5"].lower()):
        raise ValueError("Expected paired, sequential 30 fps frames from the supplied QA audio and curves.")
    names = manifest["names"]
    if names != ["taro", "ada"]:
        raise ValueError("Unexpected capture stages.")
    destinations = (image, *extra_stills, video, *((wide_still,) if wide_still else ()))
    if len(extra_stills) > 2 or len(set(p.resolve() for p in destinations)) != len(destinations):
        raise ValueError("Use distinct output paths and at most two additional stills.")
    if any(p.exists() for p in destinations):
        raise FileExistsError("Choose unused media output paths.")

    groups = gallery_pairs(work, manifest, len(extra_stills))
    first = compose(frame_dir, names, frames[0], src_fps)
    w, h = first.size
    with subprocess.Popen([
        get_ffmpeg_exe(), "-hide_banner", "-loglevel", "error", "-n",
        "-f", "rawvideo", "-pixel_format", "rgb24", "-video_size", f"{w}x{h}", "-framerate", str(fps),
        "-i", "-", "-i", str(audio), "-map", "0:v:0", "-map", "1:a:0", "-c:v", "libx264",
        "-crf", "17", "-pix_fmt", "yuv420p", "-c:a", "aac", "-b:a", "128k",
        "-shortest", "-movflags", "+faststart", "-metadata", "title=Taro and Ada / one ARKit 52 clip", str(video),
    ], stdin=subprocess.PIPE) as encoder:
        with encoder.stdin as stream:
            stream.write(first.tobytes())
            for frame in frames[1:]:
                stream.write(compose(frame_dir, names, frame, src_fps).tobytes())
        if encoder.wait() != 0:
            raise RuntimeError("FFmpeg could not encode the comparison.")
    stills = []
    for path, group in zip((image, *extra_stills), groups, strict=True):
        still = Image.new("RGB", (w, h * len(group)), PAPER)
        for i, (frame, caption) in enumerate(group):
            still.paste(compose(frame_dir, names, frame, src_fps, f"{caption}  /  "), (0, h * i))
        still.save(path)
        stills.append(still)
    if wide_still:
        separator = 24
        canvas = Image.new("RGB", (w * len(stills) + separator * (len(stills) - 1), max(s.height for s in stills)),
                           "#273442")
        for i, still in enumerate(stills):
            canvas.paste(still, (i * (w + separator), 0))
        canvas.save(wide_still)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--work", required=True, type=Path)
    parser.add_argument("--image", required=True, type=Path)
    parser.add_argument("--video", required=True, type=Path)
    parser.add_argument("--extra-still", action="append", type=Path, default=[],
                        help="Write an extra two-pose comparison (can be repeated twice).")
    parser.add_argument("--wide-still", type=Path, help="Combine the stills into one horizontal gallery.")
    args = parser.parse_args()
    build(args.work, args.image, args.video, args.extra_still, args.wide_still)
