#!/usr/bin/env python3
"""Run with python3 scripts/probe_thumbnail_smoke.py [path/to/waywallen-probe]."""
import json
import struct
import subprocess
import sys
import tempfile
from pathlib import Path


def check(probe, video):
    with video.open("rb") as source:
        frame = subprocess.check_output(
            [probe, "--thumbnail", "128"], stdin=source, timeout=10
        )
    assert struct.unpack_from("<II", frame) == (128, 72)
    assert len(frame) == 8 + 128 * 72 * 4
    red, green, blue, alpha = frame[8:12]
    assert red > 240 and green < 16 and blue < 16 and alpha == 255

    for edge in ("0", "513", "128oops"):
        with video.open("rb") as source:
            result = subprocess.run(
                [probe, "--thumbnail", edge], stdin=source, capture_output=True, timeout=10
            )
        assert result.returncode == 2 and not result.stdout

    # The default daemon protocol must still accept media queries.
    messages = [
        {"event": "configure", "programs": []},
        {"selection_version": 1, "request_id": "test", "kind": "media", "path": str(video)},
    ]
    output = subprocess.check_output(
        [probe], input="".join(json.dumps(m) + "\n" for m in messages), text=True, timeout=10
    )
    events = [json.loads(line) for line in output.splitlines()]
    assert [e["event"] for e in events] == ["ready", "configured", "resolved", "result"]
    assert events[0]["protocol_version"] == 2 and events[-1]["status"] == "ok"
    assert (events[-1]["width"], events[-1]["height"]) == (320, 180)

    video.write_bytes(b"invalid")
    with video.open("rb") as source:
        result = subprocess.run(
            [probe, "--thumbnail", "128"], stdin=source, capture_output=True, timeout=10
        )
    assert result.returncode != 0 and not result.stdout


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        video = Path(directory).resolve() / "red clip.mp4"
        subprocess.run(
            ["ffmpeg", "-v", "error", "-f", "lavfi", "-i", "color=red:s=320x180:d=1",
             "-c:v", "mpeg4", str(video)], check=True
        )
        check(sys.argv[1] if len(sys.argv) > 1 else "waywallen-probe", video)
