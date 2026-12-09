"""Write a deliberately synthetic ARKit 52 test clip; does not perform audio inference."""

import argparse
import json
from pathlib import Path
import re


ROOT = Path(__file__).resolve().parents[1]
CHANNELS = (
    ROOT / "Plugins/AILipSyncPlugin/Source/AILipSyncEditor/Public/AILipSyncARKitChannels.inl"
)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    names = re.findall(r'(?m)^AILIPSYNC_CHANNEL\("([A-Za-z]+)"\)$', CHANNELS.read_text(encoding="utf-8"))
    if len(names) != 52 or len(set(names)) != 52:
        raise ValueError("Invalid ARKit channel list")
    times = [
        (0, {}),
        (12, {"jawOpen": 0.75, "mouthFunnel": 0.2}),
        (24, {"mouthClose": 0.65}),
        (36, {"mouthPucker": 0.8}),
        (48, {}),
    ]
    frames = []
    for (left, a), (right, b) in zip(times, times[1:]):
        for index in range(left, right):
            alpha = (index - left) / (right - left)
            frames.append([round((1 - alpha) * a.get(name, 0) + alpha * b.get(name, 0), 5) for name in names])
    frames.append([0] * len(names))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with args.output.open("x", encoding="utf-8") as output:
        json.dump({"schema": "ailipsync.arkit52.v1", "fps": 30, "channels": names, "frames": frames}, output)
        output.write("\n")


if __name__ == "__main__":
    main()
