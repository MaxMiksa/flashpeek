"""Windows CLI regression; requires Pillow and FFmpeg/ffprobe on PATH.

Usage: python scripts/test-media-matrix.py FlashPeekMedia.exe --baseline old/FlashPeekMedia.exe
"""

import argparse
import ctypes as C
from ctypes import wintypes as W
import json
from pathlib import Path
import statistics
import subprocess
import tempfile
import time

from PIL import Image, ImageDraw


COLORS = [(226, 31, 49), (42, 211, 71), (49, 67, 222), (233, 211, 43)]
# Expected display order: top-left, top-right, bottom-left, bottom-right.
CORNERS = ["0123", "1032", "3210", "2301", "0213", "2031", "3120", "1302"]


def pattern(size):
    w, h = size
    image = Image.new("RGB", size)
    draw = ImageDraw.Draw(image)
    for index, color in enumerate(COLORS):
        x, y = (index % 2) * (w // 2), (index // 2) * (h // 2)
        draw.rectangle((x, y, w if x else w // 2 - 1, h if y else h // 2 - 1), fill=color)
    return image


def run(*args):
    process = subprocess.run(args, capture_output=True, text=True, timeout=30)
    if process.returncode:
        raise AssertionError(f"{args}: exit {process.returncode}: {process.stderr.strip()}")
    return process.stdout


def check_output(exe, mode, src, output, size, orientation, *options):
    metadata = json.loads(run(exe, mode, src, output, *options))
    if mode == "probe-or-poster":
        assert metadata["playable"] is True and metadata["cover"] is True, metadata
    if orientation >= 5:
        size = size[::-1]
    assert (metadata["width"], metadata["height"]) == size, (src.name, metadata, size)
    with Image.open(output) as image:
        assert image.format == "JPEG" and image.mode == "RGB" and image.getexif().get(274, 1) == 1, src.name
        w, h = image.size
        assert (metadata["imageWidth"], metadata["imageHeight"]) == (w, h), (src.name, metadata, image.size)
        assert 0 < w <= min(2048, size[0]) and 0 < h <= min(2048, size[1]) and w * h <= 3_000_000
        if max(size) <= 2048 and size[0] * size[1] <= 3_000_000:
            assert (w, h) == size, (src.name, image.size, size)
        else:
            assert (w, h) != size and abs(w - h * size[0] / size[1]) < 3, (src.name, image.size, size)
            assert max(w, h) >= 0.9 * min(2048, max(size) * (3_000_000 / (size[0] * size[1])) ** .5)
        for idx, ref in enumerate(CORNERS[orientation - 1]):
            x, y = (w // 8 if idx % 2 == 0 else w * 7 // 8), (h // 8 if idx < 2 else h * 7 // 8)
            expected = COLORS[int(ref)]
            for dx, dy in ((0, 0), (-2, -2), (2, 2)):
                actual = image.getpixel((x + dx, y + dy))
                assert max(abs(a - b) for a, b in zip(actual, expected)) <= 28, (
                    src.name, orientation, idx, actual, expected)
    output.unlink()
    return metadata


def video(ffmpeg, image, output):
    run(ffmpeg, "-v", "error", "-loop", "1", "-framerate", "30", "-i", image, "-t", "1",
        "-c:v", "libx264", "-threads", "4", "-preset", "fast", "-pix_fmt", "yuv420p", output)


def jpeg_matrix(exe, root, sizes):
    passed = 0
    for size in sizes:
        image = pattern(size)
        for subsampling in (0, 2):  # 4:4:4 and 4:2:0
            for orientation in range(1, 9):
                src = root / f"jpeg-{size[0]}x{size[1]}-{subsampling}-{orientation}.jpg"
                exif = Image.Exif()
                exif[274] = orientation
                image.save(src, exif=exif, subsampling=subsampling, quality=95)
                check_output(exe, "jpeg", src, root / "preview.jpg", size, orientation)
                src.unlink()
                passed += 1
    return passed


def rotate(ffmpeg, ffprobe, src, output, degrees):
    run(ffmpeg, "-v", "error", "-display_rotation", str(degrees), "-i", src, "-c", "copy", output)
    info = json.loads(run(ffprobe, "-v", "error", "-select_streams", "v:0",
                          "-show_entries", "stream_side_data=rotation", "-of", "json", output))
    assert info["streams"][0]["side_data_list"][0]["rotation"] % 360 == degrees


def video_frame_matrix(args, root):
    image = root / "frame-pattern.png"
    pattern((642, 482)).save(image)
    plain = root / "frame-pattern.mp4"
    video(args.ffmpeg, image, plain)
    output = root / "frame.jpg"
    for degrees, orientation in ((0, 1), (90, 8), (180, 3), (270, 6)):
        source = plain
        if degrees:
            source = root / f"frame-pattern-{degrees}.mp4"
            rotate(args.ffmpeg, args.ffprobe, plain, source, degrees)
        check_output(args.exe, "probe-or-poster", source, output, (642, 482), orientation, "--ext", "mp4", "--cover")
        frame = check_output(args.exe, "video-frame", source, output, (642, 482), orientation,
                             "--ext", "mp4", "--position-ms", "453")
        assert_seek(frame, 4333333, 467)
    print("H.264 rotation: cover and seek-frame pixels 8/8 (0/90/180/270°)", flush=True)


def assert_seek(frame, timestamp, next_ms):
    # MP4 timescale/edit-list conversion can round up by one 100 ns tick.
    assert abs(frame["frameTime100ns"] - timestamp) <= 1 and frame["nextPositionMs"] == next_ms, frame


def long_gop(args, root):
    def fixture(seconds, size):
        source = root / f"gop-{seconds}s.mp4"
        run(args.ffmpeg, "-v", "error", "-f", "lavfi", "-i", f"testsrc2=size={size}:rate=30",
            "-t", str(seconds + 2), "-c:v", "libx264", "-threads", "4", "-preset", "ultrafast",
            "-g", str(seconds * 30), "-sc_threshold", "0", "-pix_fmt", "yuv420p", source)
        data = json.loads(run(args.ffprobe, "-v", "error", "-select_streams", "v:0", "-skip_frame", "nokey",
                              "-show_entries", "frame=best_effort_timestamp_time", "-of", "json", source))
        assert [float(f["best_effort_timestamp_time"]) for f in data["frames"]] == [0, seconds], data
        return source

    def measure(exe, mode, source, *options):
        output = root / "gop-output.jpg"
        start = time.perf_counter()
        proc = subprocess.run([exe, mode, source, output, "--ext", "mp4", *options],
                              capture_output=True, text=True, timeout=5)
        millis = (time.perf_counter() - start) * 1000
        if proc.returncode == 0:
            data = json.loads(proc.stdout)
            with Image.open(output) as image:
                image.load()
                assert image.format == "JPEG" and image.size == (data["imageWidth"], data["imageHeight"]), data
            output.unlink()
        else:
            assert not output.exists(), (proc.returncode, proc.stderr)
            data = None
        return millis, data, proc.returncode

    source = fixture(12, "1920x1080")
    poster_times, seek_times, baseline_times = [], [], []
    for trial in range(args.runs):
        millis, data, code = measure(args.exe, "probe-or-poster", source, "--cover")
        assert code == 0 and data["playable"] is True and data["cover"] is True, (code, data)
        assert (data["width"], data["height"], data["imageWidth"], data["imageHeight"]) == (1920, 1080, 1280, 720), data
        poster_times.append(millis)
        variants = [(args.exe, seek_times)]
        if args.baseline:
            variants.append((args.baseline, baseline_times))
        if trial % 2:
            variants.reverse()
        for exe, times in variants:
            millis, data, code = measure(exe, "video-frame", source, "--position-ms", "12053")
            assert code == 0, (exe, code)
            assert_seek(data, 120333333, 12067)
            times.append(millis)
    def timing(values):
        return f"{statistics.median(values):.1f} ms [{', '.join(f'{v:.1f}' for v in values)}]"

    print(f"1080p/12s GOP poster asset: median {timing(poster_times)}, n={args.runs}", flush=True)
    before = f"{timing(baseline_times)} -> " if baseline_times else ""
    print(f"1080p/12s GOP first frame seek: median {before}{timing(seek_times)}, n={args.runs}", flush=True)
    _, data, code = measure(args.exe, "video-frame", source, "--position-ms", "11853")
    assert code == 0, code
    assert_seek(data, 118333333, 11867)  # Do not snap forward to the next IDR.
    _, data, code = measure(args.exe, "video-frame", source, "--position-ms", "14000")
    assert code == 0 and abs(data["frameTime100ns"] - 139666667) <= 1 and "nextPositionMs" not in data, (code, data)

    # A fixed 200 ms preroll seeks into the previous GOP (1260 frames,
    # more than the 1200-read cap) even though an IDR is just before target.
    source = fixture(42, "640x360")
    millis, data, code = measure(args.exe, "video-frame", source, "--position-ms", "42053")
    assert code == 0, code
    assert_seek(data, 420333333, 42067)
    before = ""
    if args.baseline:
        t, _, exit_code = measure(args.baseline, "video-frame", source, "--position-ms", "42053")
        before = f"{t:.1f} ms / exit {exit_code} -> "
    print(f"42s GOP seek just after IDR: {before}{millis:.1f} ms / exit 0", flush=True)


def private_peak(exe, src, output):
    """Kernel high-water mark for a job containing the helper, not a sampled RSS."""
    class BasicLimits(C.Structure):
        _fields_ = [("process_time", C.c_int64), ("job_time", C.c_int64), ("flags", W.DWORD),
                    ("min_ws", C.c_size_t), ("max_ws", C.c_size_t), ("active", W.DWORD),
                    ("affinity", C.c_size_t), ("priority", W.DWORD), ("scheduling", W.DWORD)]

    class ExtendedLimits(C.Structure):
        _fields_ = [("basic", BasicLimits), ("io", C.c_uint64 * 6), ("process_limit", C.c_size_t),
                    ("job_limit", C.c_size_t), ("peak_process", C.c_size_t), ("peak_job", C.c_size_t)]

    kernel = C.WinDLL("kernel32", use_last_error=True)
    ntdll = C.WinDLL("ntdll")
    kernel.CreateJobObjectW.argtypes = [C.c_void_p, W.LPCWSTR]
    kernel.CreateJobObjectW.restype = W.HANDLE
    kernel.OpenProcess.argtypes = [W.DWORD, W.BOOL, W.DWORD]
    kernel.OpenProcess.restype = W.HANDLE
    kernel.AssignProcessToJobObject.argtypes = [W.HANDLE, W.HANDLE]
    kernel.QueryInformationJobObject.argtypes = [W.HANDLE, C.c_int, C.c_void_p, W.DWORD, C.c_void_p]
    kernel.CloseHandle.argtypes = [W.HANDLE]
    ntdll.NtResumeProcess.argtypes = [W.HANDLE]

    def checked(value):
        if not value:
            raise C.WinError(C.get_last_error())
        return value

    job = checked(kernel.CreateJobObjectW(None, None))
    try:
        with subprocess.Popen([exe, "poster", src, output], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              creationflags=0x4) as process:  # CREATE_SUSPENDED: count allocations from startup
            handle = None
            try:
                handle = checked(kernel.OpenProcess(0x901, False, process.pid))  # SET_QUOTA | SUSPEND_RESUME | TERMINATE
                checked(kernel.AssignProcessToJobObject(job, handle))
                started = time.perf_counter()
                status = ntdll.NtResumeProcess(handle)
                if status:
                    raise RuntimeError(f"NtResumeProcess: {status:#x}")
                _, stderr = process.communicate(timeout=15)
                elapsed = (time.perf_counter() - started) * 1000
                assert process.returncode == 0, stderr.decode(errors="replace")
                limits = ExtendedLimits()
                checked(kernel.QueryInformationJobObject(job, 9, C.byref(limits), C.sizeof(limits), None))
                assert limits.peak_process > 0
                return limits.peak_process / (1024 * 1024), elapsed
            finally:
                if process.poll() is None:
                    process.kill()
                if handle:
                    kernel.CloseHandle(handle)
    finally:
        kernel.CloseHandle(job)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=lambda p: Path(p).resolve(strict=True))
    parser.add_argument("--baseline", type=lambda p: Path(p).resolve(strict=True))
    parser.add_argument("--ffmpeg", default="ffmpeg")
    parser.add_argument("--ffprobe", default="ffprobe")
    parser.add_argument("--runs", type=int, default=3)
    parser.add_argument("--mf-only", action="store_true", help="skip the JPEG and PNG regressions")
    args = parser.parse_args()
    if args.runs < 1:
        parser.error("--runs must be positive")
    with tempfile.TemporaryDirectory(prefix="preview-media-matrix-") as directory:
        root = Path(directory)
        if not args.mf_only:
            sizes = [(640, 480), (641, 480), (640, 481), (641, 481),
                     (2049, 1366), (2048, 1537), (3001, 1999), (4000, 3000)]
            print(f"JPEG pixel matrix: {jpeg_matrix(args.exe, root, sizes)}/{16 * len(sizes)}", flush=True)
            print(f"24MP+ JPEG pixel matrix: {jpeg_matrix(args.exe, root, [(6001, 4001)])}/16", flush=True)

            png = root / "alpha.png"
            image = Image.new("RGBA", (2401, 1601), (20, 104, 230, 128))
            ImageDraw.Draw(image).rectangle((0, 0, 600, 400), fill=(0, 0, 0, 0))
            image.save(png)
            png_preview = root / "preview.png"
            run(args.exe, "png", png, png_preview)
            with Image.open(png_preview) as preview:
                assert preview.mode == "RGBA"
                assert preview.getpixel((15, 15))[3] == 0
                assert max(abs(a - b) for a, b in zip(preview.getpixel((700, 500)), (20, 104, 230, 128))) <= 2
            print("PNG transparency: 1/1", flush=True)

        for w, h in ((642, 482), (482, 642), (1920, 1080), (3840, 2160)):
            image = root / "pattern.png"
            pattern((w, h)).save(image)
            plain = root / f"{w}x{h}.mp4"
            video(args.ffmpeg, image, plain)
            for degrees, orientation in ((0, 1), (90, 8), (180, 3), (270, 6)):
                src = plain
                if degrees:
                    src = root / f"{w}x{h}-{degrees}.mp4"
                    rotate(args.ffmpeg, args.ffprobe, plain, src, degrees)
                check_output(args.exe, "poster", src, root / "preview.jpg", (w, h), orientation)
        print("H.264 poster pixel matrix: 16/16", flush=True)
        video_frame_matrix(args, root)
        long_gop(args, root)

        paths = {"after": args.exe}
        if args.baseline:
            paths = {"before": args.baseline, **paths}
        results = {label: [] for label in paths}
        for trial in range(args.runs):
            labels = list(paths) if trial % 2 == 0 else list(reversed(paths))
            for label in labels:
                output = root / "poster.out"
                results[label].append(private_peak(paths[label], root / "3840x2160.mp4", output))
                output.unlink()
        for label, measurements in results.items():
            peaks, times = zip(*measurements)
            print(f"4K {label}, n={args.runs}: peak private MiB {', '.join(f'{p:.1f}' for p in peaks)}; "
                  f"median {statistics.median(peaks):.1f} MiB, {statistics.median(times):.0f} ms")


if __name__ == "__main__":
    main()
