"""Export one half-speed MP4 per matched UE closure example."""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import wave

from PIL import Image, ImageDraw, ImageFont, ImageOps

from closure_pilot import MAX_PREVIEW_SAMPLES
from lipsync_qa import digest, get_json


FPS = 30
STRIDE = 2
SLOWDOWN = 2
SIZE = (768, 332)
VARIANTS = ("original", "script", "model")
HEADINGS = ("Claire 原版", "人工修正", "模型修正")
BACKGROUND = "#101827"
TEXT = "#f1f5ff"
MUTED = "#afc3db"
ACCENT = "#9be6d4"


def frame_path(captures, clip, variant, index):
    frame = clip["start"] + STRIDE * index
    return captures / f'{clip["sample_id"]}_{variant}_{frame:05}.png'


def capture_plan(work):
    captures = work / "closure_video_frames"
    manifest = get_json(captures / "manifest.json")
    clips = manifest["clips"]
    if (manifest["fps"] != FPS or manifest["stride"] != STRIDE
            or tuple(manifest["variants"]) != VARIANTS or not 1 <= len(clips) <= MAX_PREVIEW_SAMPLES):
        raise ValueError("Unexpected closure video capture format.")
    seen = set()
    for clip in clips:
        key, start, count, center = (clip[k] for k in ("sample_id", "start", "count", "closure"))
        if (not re.fullmatch(r"[A-Za-z0-9_]{1,64}", key) or key in seen or clip["fps"] != FPS * STRIDE
                or not 1 <= count <= 42 or not 0 <= start <= center < start + STRIDE * count
                or (center - start) % STRIDE):
            raise ValueError("Invalid sample or frame range in the closure capture.")
        seen.add(key)
        for variant in VARIANTS:
            for index in range(count):
                if not frame_path(captures, clip, variant, index).is_file():
                    raise FileNotFoundError(frame_path(captures, clip, variant, index))
    return captures, clips


def audio_input(work, clip):
    bundle = work / "bundles" / clip["sample_id"]
    wav = bundle / "input.wav"
    if digest(wav, "md5") != get_json(bundle / "review.qa.json")["audio_md5"]:
        raise ValueError(f"Audio fingerprint mismatch: {wav}")
    with wave.open(str(wav), "rb") as audio:
        rate = audio.getframerate()
        if (rate, audio.getnchannels(), audio.getsampwidth()) != (16_000, 1, 2):
            raise ValueError(f"Expected mono PCM16 at 16 kHz: {wav}")
        start = round(clip["start"] * rate / clip["fps"])
        count = round(clip["count"] * rate / FPS)
        if start + count > audio.getnframes():
            raise ValueError(f"Capture duration exceeds audio: {wav}")
    slow_count = round(clip["count"] * SLOWDOWN * rate / FPS)
    duration = slow_count / rate
    fade = min(0.020, duration / 4)
    return wav, (f"atrim=start_sample={start}:end_sample={start + count},asetpts=PTS-STARTPTS,"
                 f"atempo={1 / SLOWDOWN},apad,atrim=end_sample={slow_count},afade=d={fade},"
                 f"afade=t=out:st={duration - fade:.6f}:d={fade}")


def panel_frames(captures, clip):
    output = []
    for index in range(clip["count"]):
        canvas = Image.new("RGB", SIZE, BACKGROUND)
        for col, variant in enumerate(VARIANTS):
            with Image.open(frame_path(captures, clip, variant, index)) as source:
                box = tuple(round(a * b) for a, b in
                            zip((0.350, 0.299, 0.650, 0.839), source.size * 2))
                face = source.convert("RGB").crop(box)
                panel = ImageOps.fit(face, (240, 220), method=Image.Resampling.LANCZOS)
                canvas.paste(panel, (12 + 252 * col, 61))
        output.append(canvas)
    return output


def print_frames(pipe, captures, clip, font_path, attribution):
    title, heading, small = (ImageFont.truetype(str(font_path), size) for size in (20, 16, 13))
    frames = panel_frames(captures, clip)
    center = (clip["closure"] - clip["start"]) // STRIDE
    seek_x = lambda i: 181 + round(430 * i / max(1, len(frames) - 1))
    for i, frame in enumerate(frames):
        draw = ImageDraw.Draw(frame)
        draw.text((12, 9), "Taro · 普通话闭唇修正", fill=TEXT, font=title)
        draw.text((755, 12), f'{clip["word"]} /{clip["phone"]}/  ·  {1 / SLOWDOWN:g}× 慢放',
                  fill=TEXT, font=heading, anchor="ra")
        for col, (label, color) in enumerate(zip(HEADINGS, (TEXT, "#c1dbff", ACCENT))):
            draw.text((132 + 252 * col, 40), label, fill=color, font=heading, anchor="ma")
        draw.text((12, 298), f'闭唇帧  {clip["closure"] / clip["fps"]:.3f} s', fill=TEXT, font=small)
        draw.line((181, 307, 611, 307), fill="#53677f", width=2)
        marker_x = seek_x(center)
        draw.line((marker_x, 298, marker_x, 316), fill=ACCENT, width=2)
        playhead = seek_x(i)
        draw.ellipse((playhead - 4, 303, playhead + 4, 311), fill=ACCENT if i == center else TEXT)
        if attribution:
            draw.text((755, 299), attribution, fill=MUTED, font=small, anchor="ra")
        frame_bytes = frame.tobytes()
        for _ in range(SLOWDOWN):
            pipe.write(frame_bytes)


def compose(work, output_dir, font):
    captures, clips = capture_plan(work)
    outputs = [output_dir / f"taro-closure-{i:02d}.mp4" for i in range(1, len(clips) + 1)]
    for output in outputs:
        if output.exists():
            raise FileExistsError(output)
    encoder = shutil.which("ffmpeg")
    if encoder is None:
        from imageio_ffmpeg import get_ffmpeg_exe

        encoder = get_ffmpeg_exe()
    if not font.is_file():
        raise FileNotFoundError(f"Pass --font with a CJK font file: {font}")

    source = get_json(work / "manifest.json")["source"]
    fleurs = source["name"].startswith("Google FLEURS") and source.get("license") == "CC BY 4.0"
    attribution = "FLEURS · CC BY 4.0" if fleurs else ""
    output_dir.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="closure_video_", dir=output_dir) as temporary:
        staging = Path(temporary)
        for clip, output in zip(clips, outputs):
            wav, audio_filter = audio_input(work, clip)
            command = [
                encoder, "-hide_banner", "-loglevel", "error", "-n",
                "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", f"{SIZE[0]}x{SIZE[1]}", "-r", str(FPS), "-i", "pipe:0",
                "-i", str(wav), "-map", "0:v:0", "-map", "1:a:0", "-af", audio_filter,
                "-c:v", "libx264", "-pix_fmt", "yuv420p", "-crf", "21", "-c:a", "aac", "-b:a", "80k",
                "-movflags", "+faststart", "-metadata", "title=Taro Mandarin lip-closure comparison",
            ]
            if fleurs:
                command += ["-metadata", "comment=Speech excerpt: Google FLEURS cmn_hans_cn/dev (Conneau et al., 2022), "
                                         "CC BY 4.0, https://huggingface.co/datasets/google/fleurs; trimmed and played at 0.5x."]
            with subprocess.Popen([*command, str(staging / output.name)], stdin=subprocess.PIPE) as process:
                assert process.stdin is not None
                with process.stdin:
                    print_frames(process.stdin, captures, clip, font, attribution)
                if process.wait():
                    raise RuntimeError(f"FFmpeg did not encode the closure comparison for {clip['sample_id']}.")
        for output in outputs:
            if output.exists():
                raise FileExistsError(output)
        for output in outputs:
            (staging / output.name).rename(output)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--output-dir", type=Path, required=True)
    parser.add_argument("--font", type=Path, default=Path(os.environ.get("WINDIR", "C:/Windows")) / "Fonts/msyh.ttc")
    args = parser.parse_args()
    compose(args.work, args.output_dir, args.font)
