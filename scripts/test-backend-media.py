"""Offline Windows media regressions. Uses FFmpeg, Pillow and the dataset generator’s Python dependencies."""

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
    for name in ("FlashPeek.exe", "FlashPeekRequestHost.exe", "FlashPeekMedia.exe"):
        with (suite / name).open("rb") as pe:
            pe.seek(0x3c)
            pe.seek(struct.unpack("<I", pe.read(4))[0] + 24 + 68)
            assert struct.unpack("<H", pe.read(2)) == (2,), name
    for flag, expected, code in (("--help", b"Usage: flashpeek", 0), ("--version", b"FlashPeek ", 0),
                                 ("--invalid", b"flashpeek:", 2), ("--new-window", b"flashpeek:", 2)):
        cli = subprocess.run([suite / "FlashPeek.exe", flag], capture_output=True, timeout=10)
        assert cli.returncode == code, cli
        payload = cli.stderr if code else cli.stdout
        assert not (cli.stdout if code else cli.stderr)
        assert payload.startswith(expected), cli
        if flag == "--version":
            assert payload.removeprefix(expected).strip()[0:1].isdigit(), cli
            print("CLI help/version/stderr OK: " + payload.decode("ascii").strip())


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
                        "flashpeek.exe", "flashpeekmedia.exe", "flashpeekrequesthost.exe", "flashpeek.runner.exe", "conhost.exe"}:
                    self.seen[pid] = (parent, name)
            self.samples += 1
            self.stop.wait(0.005)

    def __exit__(self, *_):
        self.stop.set()
        self.observer.join()

    def report(self):
        launchers = {"flashpeek.exe", "flashpeekmedia.exe", "flashpeekrequesthost.exe", "flashpeek.runner.exe"}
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
        assert self.samples and {"flashpeek.exe", "flashpeekmedia.exe"} <= {
            name for pid, (_, name) in self.seen.items() if in_test(pid)}
        assert not attributable, {pid: self.seen[self.seen[pid][0]] for pid in attributable}
        print(f"FlashPeek chain conhost.exe: 0 observed ({self.samples} process snapshots, 5 ms polling).")


def check_binary_office(root, samples, inspect):
    import runpy
    compound = runpy.run_path(str(Path(__file__).with_name("generate-test-dataset.py")))["compound_document"]
    doc = next(samples.glob("17-edge-07-*"))
    assert "Preview legacy binary document" in inspect(doc)["body"]
    # Give the fixture's paragraph mark a built-in Heading 2 PAPX run.
    word = bytearray(4096)
    template = doc.read_bytes()
    fib = template.index(b"\xec\xa5\xc1\x00")
    word[:] = template[fib:fib+4096]
    text = "Heading sample\r"
    word[1024:1024+len(text)*2] = text.encode("utf-16le")
    struct.pack_into("<I", word, 76, len(text))
    table = struct.pack("<BIIIHIH", 2, 16, 0, len(text), 0, 1024, 0)
    struct.pack_into("<II", word, 154+13*8, len(table), 12)
    table += struct.pack("<3I", 1024, 1024+len(text)*2, 4)
    struct.pack_into("<IIB", word, 2048, 1024, 1024+len(text)*2, 250)
    struct.pack_into("<BH", word, 2548, 2, 2)
    word[2559] = 1
    headed = root / "heading.doc"
    compound(headed, {"0Table": table, "WordDocument": word})
    assert inspect(headed)["body"] == "## Heading sample"
    cycle = bytearray(doc.read_bytes())
    sector = struct.unpack_from("<I", cycle, 48)[0]
    fat = struct.unpack_from("<I", cycle, 76)[0]
    struct.pack_into("<I", cycle, (fat + 1) * 512 + sector * 4, sector)
    bad = root / "cycle.doc"
    bad.write_bytes(cycle)
    assert inspect(bad)["notice"]["code"] == "office-legacy"

    def record(kind, body=b""):
        return struct.pack("<HH", kind, len(body)) + body
    def bof(kind):
        return record(0x809, struct.pack("<HH", 0x600, kind) + bytes(12))
    def bounds(at):
        return record(0x85, struct.pack("<IBBBB", at, 0, 0, 4, 0) + b"Grid")
    sst = record(0xfc, struct.pack("<IIHB", 1, 1, 5, 0) + b"Nor") + record(0x3c, b"\x00th")
    globals_ = bof(5) + record(0xe0, bytes(20)) + record(0xe0, struct.pack("<HH", 0, 14) + bytes(16)) + sst
    offset = len(globals_ + bounds(0) + record(10))
    cell = struct.pack("<HHH", 0, 0, 0)
    values = record(0xfd, cell + bytes(4)) + record(0x203, struct.pack("<HHHd", 1, 0, 0, 42.5))
    values += record(0x205, struct.pack("<HHHBB", 1, 1, 0, 1, 0))
    values += record(6, struct.pack("<HHHd", 2, 0, 0, 1234) + bytes(8))
    values += record(0x203, struct.pack("<HHHd", 3, 0, 1, 1))  # 1900-01-01, not OLE day 1
    values += record(0x27e, struct.pack("<HHHi", 4, 0, 0, 777 << 2 | 2))
    sheet = bof(16) + values + record(0xe5, struct.pack("<5H", 1, 0, 0, 0, 1)) + record(10)
    xls = root / "sheet.xls"
    compound(xls, {"Workbook": globals_ + bounds(offset) + record(10) + sheet})
    payload = inspect(xls)
    assert payload["officeSheets"][0]["name"] == "Grid" and payload["officeSheets"][0]["merges"]
    assert all(s in payload["body"] for s in ("North", "42", "TRUE", "1234", "777", r"1900\-01\-01"))
    compound(xls, {"Workbook": bof(5) + record(0x2f, bytes(12)) + record(10)})
    assert inspect(xls)["notice"]["code"] == "office-protected"

    def atom(kind, body, flags=0):
        return struct.pack("<HHI", flags, kind, len(body)) + body
    listing = b"".join(atom(1011, struct.pack("<I", i) + bytes(16)) for i in (3, 2))
    document = atom(1000, atom(4080, listing, 15), 15)
    first = atom(1006, atom(4000, "Second page".encode("utf-16le")), 15)
    slides = document + first + atom(1006, atom(4008, b"First page"), 15)
    directory = atom(6002, struct.pack("<4I", 3 << 20 | 1, 0, len(document), len(document + first)))
    edit = atom(4085, bytes(12) + struct.pack("<II", len(slides), 1) + bytes(8))
    current = atom(4086, struct.pack("<III", 20, 0xe391c05f, len(slides + directory)) + bytes(12))
    ppt = root / "deck.ppt"
    compound(ppt, {"Current User": current, "PowerPoint Document": slides + directory + edit})
    assert [s["title"] for s in inspect(ppt)["officeSlides"]] == ["First page", "Second page"]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("test_workspace", type=Path, nargs="?", help="Offline test workspace printed by Test-Preview.ps1")
    parser.add_argument("--cross-volume-root", type=Path, default=Path(__file__).resolve().parents[1],
                        help="Writable alternate drive for the bounded-copy fallback (default: repo)")
    parser.add_argument("--baseline", type=Path, help="Optional offline test workspace from the previous version")
    opts = parser.parse_args()
    suite = opts.test_workspace or next((path for path in
        sorted(Path(tempfile.gettempdir()).glob("flashpeek-tests-*"), key=os.path.getmtime, reverse=True)
        if all((path / name).is_file() for name in ("UpdaterTests.exe", "RequestTests.exe", "FlashPeek.exe", "FlashPeekMedia.exe"))), None)
    if suite is None:
        parser.error("Run scripts/Test-Preview.ps1 first or pass the printed workspace.")
    suite = suite.resolve()
    baseline = opts.baseline.resolve() if opts.baseline else None
    if baseline:
        baseline_worker = baseline / "FlashPeekMedia.exe"
        if not baseline_worker.is_file():
            baseline_worker = (baseline / "PreviewMedia.exe").resolve(strict=True)  # Historical baseline.
    with contextlib.ExitStack() as stack:
        root = Path(stack.enter_context(tempfile.TemporaryDirectory(prefix="preview-media-regression-")))
        requests = root / "requests"
        cross_requests = (Path(stack.enter_context(tempfile.TemporaryDirectory(
            prefix="preview-media-cross-volume-", dir=opts.cross_volume_root)))
            if root.drive.casefold() != opts.cross_volume_root.resolve().drive.casefold() else None)

        def inspect(path, staging=requests):
            import ctypes
            raw = run(suite / "RequestTests.exe", "--inspect", path, staging, suite / "FlashPeekMedia.exe")
            try:
                return json.loads(raw)
            except UnicodeDecodeError:
                return json.loads(raw.decode("cp" + str(ctypes.windll.kernel32.GetOEMCP())))

        samples = Path(__file__).resolve().parents[1] / "test-data"
        atlas = inspect(next(samples.glob("07-svg-03-*")))
        assert atlas["visualSource"] == {"kind": "svg", "staged": True} and "textPaging" not in atlas
        edge = root / "boundary.svg"
        edge.write_bytes(b"<svg>" + b" " * ((2 << 20) - 11) + b"</svg>")
        assert inspect(edge)["visualSource"]["staged"]
        with edge.open("ab") as stream:
            stream.write(b" ")
        paged = inspect(edge)
        assert "textPaging" in paged and "visualSource" not in paged
        for _ in range(3):
            ms, book = elapsed(lambda: inspect(next(samples.glob("10-xlsx-03-*"))))
            assert len(book["officeSheets"]) == 5 and book["bodyFormat"] == "office-markdown" and book["truncated"]
            print(f"Large XLSX: {len(book['officeSheets'])} sheets, {ms:.0f} ms including process startup")
        movie = inspect(next(samples.glob("13-video-03-*")))
        assert movie["media"]["width"] == 3840 and movie["media"]["height"] == 2160 and "poster" not in movie
        check_binary_office(root, samples, inspect)
        mp4 = root / "poster.mp4"
        encode("-f", "lavfi", "-i", "color=c=blue:s=4224x2160:r=2", "-t", "1",
               "-c:v", "libx264", "-threads", "2", "-preset", "ultrafast", mp4)
        with Consoles() as consoles:
            check_cli(suite)
            merged, separate = [], []
            for idx in range(7):
                jpg = root / f"combined-{idx}.jpg"
                time_ms, payload = elapsed(lambda: run(suite / "FlashPeekMedia.exe", "probe-or-poster",
                                                       mp4, jpg, "--ext", "mp4"))
                assert json.loads(payload)["poster"] and jpg.is_file()
                merged.append(time_ms)
                jpg.unlink()
                if baseline:
                    def old_poster():
                        probe = subprocess.run([baseline_worker, "probe", mp4, "mp4"],
                                               capture_output=True, timeout=10)
                        assert probe.returncode == 3
                        run(baseline_worker, "poster", mp4, jpg, "--ext", "mp4")
                    separate.append(elapsed(old_poster)[0])
                    jpg.unlink()
        consoles.report()
        report("Over-limit MP4 native probe+poster / probe-or-poster", merged, separate)
        for extension in ("mp4", "m4v", "mov", "mkv", "webm"):
            path = root / ("poster." + extension)
            if extension == "webm":
                encode("-i", mp4, "-c:v", "libvpx-vp9", "-deadline", "realtime", "-cpu-used", "8", "-threads", "4", path)
            elif extension != "mp4":
                encode("-i", mp4, "-c", "copy", path)
            rendered = inspect(path)
            assert rendered.get("poster") and "media" not in rendered, (extension, rendered)
            assert (rendered["width"], rendered["height"]) == (4224, 2160), rendered
            assert rendered["imageWidth"] <= 2048 and rendered["imageWidth"] * rendered["imageHeight"] <= 3_000_000

        timed = root / "timed.mp4"
        encode("-f", "lavfi", "-i", "color=red:s=64x40:r=10:d=1",
               "-f", "lavfi", "-i", "color=blue:s=64x40:r=10:d=1",
               "-filter_complex", "[0:v][1:v]concat=n=2:v=1:a=0",
               "-c:v", "libx264", "-g", "40", "-keyint_min", "40", "-sc_threshold", "0",
               "-pix_fmt", "yuv420p", timed)
        for position, expected, channel in ((850, 8_000_000, 0), (1050, 10_000_000, 2), (1950, 19_000_000, 2)):
            still = root / f"frame-{position}.jpg"
            frame_reply = json.loads(run(suite / "FlashPeekMedia.exe", "video-frame", timed, still,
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
            combined = json.loads(run(suite / "FlashPeekMedia.exe", "probe-or-poster", wav,
                                      cross_requests / "unused.jpg", "--ext", "wav", "--stage", staged_pcm))
            mf = json.loads(run(suite / "FlashPeekMedia.exe", "probe", staged_pcm, "wav"))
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
                                              suite / "FlashPeekMedia.exe")))
                if baseline:
                    old.append(elapsed(lambda: run(baseline / "RequestTests.exe", "--inspect", path, staging,
                                                   baseline_worker))[0])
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
            assert result.get("visualSource") == {"kind": extension, "asset": "visual." + extension, "width": 16, "height": 16, "deferred": True}, result

        avif = root / "image.avif"
        encode("-f", "lavfi", "-i", "color=c=red:s=64x32:r=1", "-frames:v", "1", "-c:v", "libaom-av1", avif)
        modern = inspect(avif)
        if "image" in modern:
            assert (modern["width"], modern["height"]) == (64, 32), modern
        else:
            assert modern["notice"]["code"] == "image-codec-unavailable" and modern["noticeDetail"], modern
        print("Backend media: five over-limit posters, timestamped frames, 128 MiB playback, animated originals and AVIF passed."
              + (" Cross-volume playback passed." if cross_requests else ""))


if __name__ == "__main__":
    main()
