"""Offline Windows media regressions. Requires FFmpeg and Pillow on PATH."""

import argparse
import contextlib
import json
from pathlib import Path
import struct
import subprocess
import tempfile

from PIL import Image


def run(*args):
    return subprocess.run(args, check=True, capture_output=True, timeout=40).stdout


def encode(*args):
    run("ffmpeg", "-v", "error", "-nostdin", *args)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("test_workspace", type=Path, help="Offline test workspace printed by Test-Preview.ps1")
    parser.add_argument("--cross-volume-root", type=Path, help="Optional alternate drive to exercise the streamed-copy fallback")
    opts = parser.parse_args()
    suite = opts.test_workspace.resolve()
    with contextlib.ExitStack() as stack:
        root = Path(stack.enter_context(tempfile.TemporaryDirectory(prefix="preview-media-regression-")))
        requests = root / "requests"
        cross_requests = (Path(stack.enter_context(tempfile.TemporaryDirectory(
            prefix="preview-media-cross-volume-", dir=opts.cross_volume_root))) if opts.cross_volume_root else None)

        def inspect(path, staging=requests):
            return json.loads(run(suite / "RequestTests.exe", "--inspect", path, staging, suite / "PreviewMedia.exe"))

        mp4 = root / "poster.mp4"
        encode("-f", "lavfi", "-i", "color=c=blue:s=3840x2160:r=2", "-t", "1",
               "-c:v", "libx264", "-threads", "2", "-preset", "ultrafast", mp4)
        for extension in ("mp4", "m4v", "mov", "mkv", "webm"):
            path = root / ("poster." + extension)
            if extension == "webm":
                encode("-i", mp4, "-c:v", "libvpx-vp9", "-deadline", "realtime", "-cpu-used", "8", "-threads", "4", path)
            elif extension != "mp4":
                encode("-i", mp4, "-c", "copy", path)
            rendered = inspect(path)
            assert rendered.get("poster") and "media" not in rendered, (extension, rendered)
            assert (rendered["width"], rendered["height"]) == (3840, 2160), rendered
            assert rendered["imageWidth"] <= 2048 and rendered["imageWidth"] * rendered["imageHeight"] <= 3_000_000

        timed = root / "timed.mp4"
        encode("-f", "lavfi", "-i", "color=red:s=64x40:r=10:d=1",
               "-f", "lavfi", "-i", "color=blue:s=64x40:r=10:d=1",
               "-filter_complex", "[0:v][1:v]concat=n=2:v=1:a=0",
               "-c:v", "libx264", "-g", "40", "-keyint_min", "40", "-sc_threshold", "0",
               "-pix_fmt", "yuv420p", timed)
        for position, expected, channel in ((850, 8_000_000, 0), (1050, 10_000_000, 2), (1950, 19_000_000, 2)):
            still = root / f"frame-{position}.jpg"
            frame_reply = json.loads(run(suite / "PreviewMedia.exe", "video-frame", timed, still,
                                         "--ext", "mp4", "--position-ms", str(position)))
            assert frame_reply["frameTime100ns"] == expected, frame_reply
            with Image.open(still) as frame_image:
                pixel = frame_image.convert("RGB").getpixel((32, 20))
                assert pixel[channel] > 180 and pixel[2 - channel] < 50, pixel

        large = root / "large.mp4"
        encode("-f", "lavfi", "-i", "color=c=blue:s=1280x720:r=2", "-t", "1",
               "-c:v", "libx264", "-threads", "2", "-preset", "ultrafast", large)
        target = 128 * 1024 * 1024
        payload = target - large.stat().st_size
        with large.open("ab") as stream:
            stream.write(struct.pack(">I4s", payload, b"free"))
            stream.truncate(target)
        large_media = inspect(large)
        assert large_media["size"] == target and large_media["media"]["width"] == 1280, large_media
        if cross_requests:
            copied = inspect(large, cross_requests)
            assert copied == large_media, copied

        frame = Image.new("RGB", (16, 16), "red")
        next_frame = Image.new("RGB", (16, 16), "blue")
        for extension in ("gif", "webp"):
            image = root / ("anim." + extension)
            frame.save(image, save_all=True, append_images=[next_frame], duration=100, loop=0)
            result = inspect(image)
            assert result.get("visualSource") == {"kind": extension, "asset": "visual." + extension, "width": 16, "height": 16}, result

        avif = root / "image.avif"
        encode("-f", "lavfi", "-i", "color=c=red:s=64x32:r=1", "-frames:v", "1", "-c:v", "libaom-av1", avif)
        modern = inspect(avif)
        if "image" in modern:
            assert (modern["width"], modern["height"]) == (64, 32), modern
        else:
            assert modern["notice"]["code"] == "image-codec-unavailable" and modern["noticeDetail"], modern
        print("Backend media: five 4K posters, timestamped frames, 128 MiB playback, animated originals and AVIF passed."
              + (" Cross-volume playback passed." if cross_requests else ""))


if __name__ == "__main__":
    main()
