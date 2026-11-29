"""Offline Windows media regressions. Requires FFmpeg and Pillow on PATH."""

import argparse
import contextlib
import json
import os
from pathlib import Path
from statistics import median
import struct
import subprocess
import sys
import tempfile
import threading
import time

from PIL import Image
sys.dont_write_bytecode = True
from benchmark.observe_windows import processes


def run(*args):
    return subprocess.run(args, check=True, capture_output=True, timeout=40,
                          creationflags=subprocess.CREATE_NO_WINDOW).stdout


def encode(*args):
    run("ffmpeg", "-v", "error", "-nostdin", *args)


def elapsed(fn):
    now = time.perf_counter()
    result = fn()
    return (time.perf_counter() - now) * 1000, result


def report(label, values, baseline=None):
    before = f"{median(baseline):.1f} -> " if baseline else ""
    print(f"{label}: {before}{median(values):.1f} ms (median, n={len(values)})")


def check_cli(suite):
    # No CREATE_NO_WINDOW on GUI entry points: test their own PE subsystem
    # and leave both stdout and stderr redirected in the launcher.
    for name in ("Preview.exe", "PreviewRequestHost.exe", "PreviewMedia.exe"):
        with (suite / name).open("rb") as pe:
            pe.seek(0x3c)
            pe.seek(struct.unpack("<I", pe.read(4))[0] + 24 + 68)
            assert struct.unpack("<H", pe.read(2)) == (2,), name
    for flag, expected, code in (("--help", b"Usage: preview", 0), ("--version", None, 0),
                                 ("--invalid", b"preview:", 2), ("--new-window", b"preview:", 2)):
        cli = subprocess.run([suite / "Preview.exe", flag], capture_output=True, timeout=10)
        assert cli.returncode == code, cli
        payload = cli.stderr if code else cli.stdout
        assert not (cli.stdout if code else cli.stderr)
        assert (expected in payload if expected else payload.strip()[0:1].isdigit()), cli
        if flag == "--version":
            print("CLI help/version/stderr OK; version " + payload.decode("ascii").strip())


class Consoles:
    def __enter__(self):
        self.stop = threading.Event()
        self.initial = {pid for pid, _, _ in processes()}
        self.seen = {}
        self.samples = 0
        self.observer = threading.Thread(target=self.observe, daemon=True)
        self.observer.start()
        return self

    def observe(self):
        while not self.stop.is_set():
            for pid, parent, name in processes():
                if pid not in self.initial and name in {
                        "preview.exe", "previewmedia.exe", "previewrequesthost.exe", "preview.runner.exe", "conhost.exe"}:
                    self.seen[pid] = (parent, name)
            self.samples += 1
            self.stop.wait(0.005)

    def __exit__(self, *_):
        self.stop.set()
        self.observer.join()

    def report(self):
        launchers = {"preview.exe", "previewmedia.exe", "previewrequesthost.exe", "preview.runner.exe"}
        def in_test(pid):
            for _ in range(5):
                if pid == os.getpid():
                    return True
                if pid not in self.seen:
                    break
                pid = self.seen[pid][0]
            return False
        attributable = {pid for pid, (parent, name) in self.seen.items() if name == "conhost.exe" and
                        self.seen.get(parent, (None, None))[1] in launchers and in_test(pid)}
        assert self.samples and {"preview.exe", "previewmedia.exe"} <= {
            name for pid, (_, name) in self.seen.items() if in_test(pid)}
        assert not attributable, {pid: self.seen[self.seen[pid][0]] for pid in attributable}
        print(f"Preview chain conhost.exe: 0 observed ({self.samples} process snapshots, 5 ms polling).")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("test_workspace", type=Path, nargs="?", help="Offline test workspace printed by Test-Preview.ps1")
    parser.add_argument("--cross-volume-root", type=Path, default=Path(__file__).resolve().parents[1],
                        help="Writable alternate drive for the bounded-copy fallback (default: repo)")
    parser.add_argument("--baseline", type=Path, help="Optional offline test workspace from the previous version")
    opts = parser.parse_args()
    suite = opts.test_workspace or next((path for path in
        sorted(Path(tempfile.gettempdir()).glob("preview-tests-*"), key=os.path.getmtime, reverse=True)
        if all((path / name).is_file() for name in ("UpdaterTests.exe", "RequestTests.exe", "Preview.exe", "PreviewMedia.exe"))), None)
    if suite is None:
        parser.error("Run scripts/Test-Preview.ps1 first or pass the printed workspace.")
    suite = suite.resolve()
    baseline = opts.baseline.resolve() if opts.baseline else None
    with contextlib.ExitStack() as stack:
        root = Path(stack.enter_context(tempfile.TemporaryDirectory(prefix="preview-media-regression-")))
        requests = root / "requests"
        cross_requests = (Path(stack.enter_context(tempfile.TemporaryDirectory(
            prefix="preview-media-cross-volume-", dir=opts.cross_volume_root)))
            if root.drive.casefold() != opts.cross_volume_root.resolve().drive.casefold() else None)

        def inspect(path, staging=requests):
            return json.loads(run(suite / "RequestTests.exe", "--inspect", path, staging, suite / "PreviewMedia.exe"))

        mp4 = root / "poster.mp4"
        encode("-f", "lavfi", "-i", "color=c=blue:s=3840x2160:r=2", "-t", "1",
               "-c:v", "libx264", "-threads", "2", "-preset", "ultrafast", mp4)
        with Consoles() as consoles:
            check_cli(suite)
            merged, separate = [], []
            for idx in range(7):
                jpg = root / f"combined-{idx}.jpg"
                time_ms, payload = elapsed(lambda: run(suite / "PreviewMedia.exe", "probe-or-poster",
                                                       mp4, jpg, "--ext", "mp4"))
                assert json.loads(payload)["poster"] and jpg.is_file()
                merged.append(time_ms)
                jpg.unlink()
                if baseline:
                    def old_poster():
                        probe = subprocess.run([baseline / "PreviewMedia.exe", "probe", mp4, "mp4"],
                                               capture_output=True, timeout=10)
                        assert probe.returncode == 3
                        run(baseline / "PreviewMedia.exe", "poster", mp4, jpg, "--ext", "mp4")
                    separate.append(elapsed(old_poster)[0])
                    jpg.unlink()
        consoles.report()
        report("4K MP4 native probe+poster / probe-or-poster", merged, separate)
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
            wav = root / "cross.wav"
            # Exactly 64 MiB, real PCM data instead of a sparse zero fixture.
            header = struct.pack("<4sI4s4sIHHIIHH4sI", b"RIFF", (64 << 20) - 8, b"WAVE",
                                 b"fmt ", 16, 1, 2, 48000, 192000, 4, 16, b"data", (64 << 20) - 44)
            with wav.open("wb") as stream:
                stream.write(header)
                pcm = struct.pack("<hh", 3072, -3072) * ((1 << 20) // 4)
                for idx in range(64):
                    stream.write(pcm if idx < 63 else pcm[:-len(header)])
            assert wav.stat().st_size == 64 << 20
            reply = inspect(wav, cross_requests)
            assert reply["media"]["kind"] == "audio" and reply["media"]["asset"] == "media.wav", reply
            staged_pcm = cross_requests / "verify.wav"
            combined = json.loads(run(suite / "PreviewMedia.exe", "probe-or-poster", wav,
                                      cross_requests / "unused.jpg", "--ext", "wav", "--stage", staged_pcm))
            mf = json.loads(run(suite / "PreviewMedia.exe", "probe", staged_pcm, "wav"))
            assert combined["playable"] and combined["durationMs"] == mf["durationMs"] == reply["media"]["durationMs"]
            decoded = run("ffmpeg", "-v", "error", "-nostdin", "-i", staged_pcm, "-t", "0.05",
                          "-f", "s16le", "-")
            assert decoded == pcm[:48_000 // 20 * 4]
            staged_pcm.unlink()

        log = root / "large.log"
        line = b"INFO preview benchmark status=200 elapsed=038ms fixture record\n"
        with log.open("wb") as stream:
            stream.write(line * ((32 << 20) // len(line) + 1))
            stream.truncate(32 << 20)
        small = root / "small.txt"
        small.write_text("Small plain text fixture.\n" * 80, encoding="utf8")
        cases = [("32 MiB log", log, requests, "paging"), ("Small text", small, requests, "body")]
        if cross_requests:
            cases.insert(0, (f"{root.drive}->{cross_requests.drive} 64 MiB WAV", wav, cross_requests, "media"))
        for label, path, staging, key in cases:
            prepares, new, old = [], [], []
            for _ in range(7):
                prepares.append(json.loads(run(suite / "RequestTests.exe", "--measure", path, staging,
                                              suite / "PreviewMedia.exe")))
                if baseline:
                    old.append(elapsed(lambda: run(baseline / "RequestTests.exe", "--inspect", path, staging,
                                                   baseline / "PreviewMedia.exe"))[0])
                    new.append(elapsed(lambda: inspect(path, staging))[0])
            assert all(row[key] and row["size"] == path.stat().st_size for row in prepares), prepares
            if baseline:
                report(label + " (offline process incl. cleanup)", new, old)
            report(label + " (Stage to publish only)", [row["milliseconds"] for row in prepares])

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
