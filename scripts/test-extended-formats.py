"""Windows CLI regression; requires Pillow and FFmpeg on PATH."""

import argparse
import ctypes
from ctypes import wintypes
import json
import math
import os
from pathlib import Path
import random
import struct
import subprocess
import tempfile
import time

from PIL import Image, ImageDraw


MIB = 1024 * 1024
RED = (216, 35, 52, 255)
GREEN = (29, 188, 65, 255)
BLUE = (27, 47, 214, 255)
YELLOW = (220, 201, 29, 255)


class MemoryCounters(ctypes.Structure):
    _fields_ = [("cb", wintypes.DWORD), ("page_faults", wintypes.DWORD)] + [
        (field, ctypes.c_size_t) for field in (
            "peak_working_set", "working_set", "peak_paged_pool", "paged_pool",
            "peak_nonpaged_pool", "nonpaged_pool", "commit", "peak_commit", "private_usage",
        )
    ]


def run(worker, mode, source, output, memory_limit=160):
    started = time.perf_counter()
    with subprocess.Popen(
        [str(worker), mode, str(source), str(output)],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, encoding="ascii",
        creationflags=subprocess.CREATE_NO_WINDOW,
    ) as job:
        try:
            stdout, stderr = job.communicate(timeout=7)
        except subprocess.TimeoutExpired:
            job.kill()
            job.communicate()
            raise AssertionError(f"{mode}: worker exceeded the outer 7 second deadline") from None
        elapsed = (time.perf_counter() - started) * 1000
        counters = MemoryCounters()
        counters.cb = ctypes.sizeof(counters)
        # Query the retained process handle, not a PID or a sampled RSS.
        if not process_memory(int(job._handle), ctypes.byref(counters), counters.cb):
            raise ctypes.WinError(ctypes.get_last_error())
        assert 0 < counters.peak_commit <= memory_limit * MIB, (mode, counters.peak_commit)
        return job.returncode, stdout, stderr, counters.peak_commit / MIB, elapsed


def pattern(size, alpha=False):
    w, h = size
    image = Image.new("RGBA", size, RED)
    draw = ImageDraw.Draw(image)
    draw.rectangle((w // 2, 0, w - 1, h // 2 - 1), fill=GREEN)
    draw.rectangle((0, h // 2, w // 2 - 1, h - 1), fill=BLUE)
    draw.rectangle((w // 2, h // 2, w - 1, h - 1), fill=YELLOW)
    if alpha:
        draw.rectangle((0, 0, w // 5, h // 5), fill=(0, 0, 0, 0))
        draw.rectangle((w * 3 // 5, 0, w - 1, h // 2 - 1), fill=(*GREEN[:3], 112))
    return image


def save_bmp_v5(image, dest):
    # BI_BITFIELDS + explicit RGBA masks; the unused byte in a 32-bit
    # BI_RGB bitmap is not defined to be alpha.
    w, h = image.size
    pixels = image.tobytes("raw", "BGRA")
    info = struct.pack("<IiiHHIIiiII5I", 124, w, -h, 1, 32, 3, len(pixels), 0, 0, 0, 0,
                       0xff0000, 0xff00, 0xff, 0xff000000, 0x73524742).ljust(124, b"\0")
    bitmap = struct.pack("<2sIHHI", b"BM", 14 + len(info) + len(pixels), 0, 0, 14 + len(info))
    dest.write_bytes(bitmap + info + pixels)


def fixtures(root):
    photo = pattern((6000, 4000)).convert("RGB")
    noise = random.Random(55119).randbytes(1800 * 1500)
    photo.paste(Image.frombytes("L", (1800, 1500), noise), (4200, 2500))
    photo.save(root / "large.jpg", quality=90, subsampling=0)
    exif = Image.Exif()
    exif[274] = 6  # Clockwise 90 degrees.
    photo.save(root / "progressive.jpg", quality=85, progressive=True, exif=exif)
    del photo
    pattern((10001, 4801)).convert("RGB").save(root / "near-limit.jpg", quality=85)
    pattern((10000, 5000)).convert("RGB").save(root / "progressive-50mp.jpg", quality=85,
                                              progressive=True, subsampling=0, exif=exif)
    pattern((12001, 1000)).convert("RGB").save(root / "too-wide.jpg", quality=85)
    pattern((10000, 5001)).convert("RGB").save(root / "too-many-pixels.jpg", quality=85)

    rgba = pattern((96, 64), alpha=True)
    rgb = rgba.convert("RGB")
    rgba.save(root / "alpha.webp", lossless=True)
    rgba.save(root / "orientation.webp", lossless=True, exif=exif)
    rgb.save(root / "small.bmp")
    save_bmp_v5(rgba, root / "alpha.bmp")
    pattern((3500, 3000)).convert("RGB").save(root / "large.bmp")
    rgba.resize((96, 96)).save(root / "alpha.ico", sizes=[(16, 16), (32, 32), (96, 96)])
    last = Image.new("RGBA", rgba.size, (116, 33, 189, 255))
    rgba.save(root / "still.gif", disposal=2)
    first_frame = (root / "still.gif").read_bytes()
    rgba.save(root / "animated.gif", save_all=True, append_images=[last], duration=100, loop=0, disposal=2)
    with Image.open(root / "animated.gif") as encoded:
        assert encoded.n_frames == 2
    animation = (root / "animated.gif").read_bytes()
    assert len(animation) > len(first_frame) and animation[-1] == 0x3b
    # Cut past the first frame but within the second. Later malformed data
    # must not reach WIC, let alone be decoded.
    (root / "broken-second.gif").write_bytes(animation[:-12])
    offset = bytearray(first_frame)
    offset[6:10] = struct.pack("<HH", 128, 96)
    image_descriptor = 13 + 3 * (2 << (offset[10] & 7))
    assert offset[image_descriptor:image_descriptor + 2] == b"!\xf9"
    image_descriptor += 8
    assert offset[image_descriptor] == 0x2c
    offset[image_descriptor + 1:image_descriptor + 5] = struct.pack("<HH", 24, 20)
    (root / "offset.gif").write_bytes(offset)
    rgba.save(root / "animated.webp", save_all=True, append_images=[last], duration=100, lossless=True)
    rgb.save(root / "poster-source.png")
    subprocess.run(["ffmpeg", "-v", "error", "-i", str(root / "poster-source.png"), "-frames:v", "1",
                    "-c:v", "libx264", "-pix_fmt", "yuv420p", str(root / "poster.mp4")], check=True)
    rgba.save(root / "alpha.png")
    rgba.save(root / "animated.png", save_all=True, append_images=[last], duration=100)
    rgba.save(root / "pages.tiff", save_all=True, append_images=[last], tiffinfo={274: 6},
              compression="tiff_deflate")

    pattern((2400, 1500)).convert("RGB").save(root / "single.pdf", resolution=96)
    page = pattern((2200, 2000)).convert("RGB")
    page.save(root / "multiple.pdf", save_all=True, append_images=[last.convert("RGB")], resolution=96)
    (root / "broken.pdf").write_bytes(b"%PDF-1.7\r\ninvalid content\r\n")
    oversized = root / "too-big.pdf"
    oversized.write_bytes((root / "single.pdf").read_bytes())
    with oversized.open("r+b") as stream:
        stream.truncate(32 * MIB + 1)


def bounded(w, h):
    factor = min(1, 2048 / max(w, h), math.sqrt(3_000_000 / (w * h)))
    return max(1, int(w * factor)), max(1, int(h * factor))


def near_pixel(image, x, y, expected, tolerance):
    actual = image.getpixel((int(x * image.width), int(y * image.height)))
    assert actual[3] == expected[3], (x, y, actual, expected)
    # Premultiplied scalers need not preserve the unused RGB of fully transparent pixels.
    assert not expected[3] or all(abs(a - b) <= tolerance for a, b in zip(actual[:3], expected[:3])), (
        x, y, actual, expected,
    )


def check(worker, root, mode, file, size, *, rotation=False, alpha=None, output_size=None, pages=None, memory_limit=160):
    output = root / "preview.tmp"
    rc, stdout, stderr, peak, elapsed = run(worker, mode, root / file, output, memory_limit)
    assert rc == 0, (file, rc, stderr)
    record = json.loads(stdout)
    expected = size[::-1] if rotation else size
    assert (record["width"], record["height"]) == expected, (file, record)
    assert record.get("pageCount") == pages, (file, record)
    dw, dh = record["imageWidth"], record["imageHeight"]
    assert 1 <= dw <= min(2048, expected[0]) and 1 <= dh <= min(2048, expected[1]) and dw * dh <= 3_000_000
    assert output_size is None or (dw, dh) == output_size, (file, record)
    assert 0 < output.stat().st_size <= 12 * MIB
    with Image.open(output) as encoded:
        assert encoded.format == ("JPEG" if mode in ("jpeg", "poster") else "PNG"), file
        assert getattr(encoded, "n_frames", 1) == 1 and encoded.size == (dw, dh)
        image = encoded.convert("RGBA")
    output.unlink()

    def pixel(x, y, color, tolerance):
        if alpha == "offset":
            x, y = (24 + x * 96) / 128, (20 + y * 64) / 96
        if rotation:
            x, y = 1 - y, x
        near_pixel(image, x, y, color, tolerance)

    pixel(.32, .26, RED, 12)
    pixel(.74, .26, (*GREEN[:3], 112) if alpha == "rgba" else GREEN, 12)
    pixel(.26, .74, BLUE, 12)
    if alpha is not None:
        if alpha != "opaque":
            pixel(.07, .08, (0, 0, 0, 0), 0)
        if alpha == "offset":
            near_pixel(image, .04, .04, (0, 0, 0, 0), 0)
    else:
        pixel(.64, .58, YELLOW, 12)
    print(f"PASS {file:<20} {dw:4}x{dh:<4}  {peak:6.2f} MiB peak private commit  {elapsed:7.1f} ms")
    return peak


def reject(worker, root, mode, source):
    output = root / "reject.tmp"
    rc, stdout, stderr, _, _ = run(worker, mode, source, output)
    assert rc != 0 and not stdout and not output.exists(), (str(source), rc, stdout, stderr)


def security_checks(worker, root):
    for mode, name in (
        ("jpeg", "too-wide.jpg"), ("jpeg", "too-many-pixels.jpg"), ("pdf", "broken.pdf"),
        ("pdf", "too-big.pdf"), ("webp", "animated.webp"), ("png", "animated.png"), ("gif", "alpha.png"),
    ):
        reject(worker, root, mode, root / name)
    reject(worker, root, "pdf", "https://example.invalid/single.pdf")
    output = root / "existing.tmp"
    output.write_bytes(b"do not replace")
    rc, stdout, _, _, _ = run(worker, "pdf", root / "single.pdf", output)
    assert rc != 0 and not stdout and output.read_bytes() == b"do not replace"

    real_dir = root / "ordinary"
    real_dir.mkdir()
    (real_dir / "file.pdf").write_bytes((root / "single.pdf").read_bytes())
    junction = root / "junction"
    subprocess.run(["cmd.exe", "/d", "/c", "mklink", "/J", str(junction), str(real_dir)],
                   check=True, capture_output=True)
    try:
        reject(worker, root, "pdf", junction / "file.pdf")
        reject(worker, root, "pdf", junction)
        rc, stdout, _, _, _ = run(worker, "pdf", root / "single.pdf", junction / "blocked.tmp")
        assert rc != 0 and not stdout and not (real_dir / "blocked.tmp").exists()
    finally:
        junction.rmdir()
    source = str(real_dir / "file.pdf")
    if not set_attributes(source, 0x1000):  # FILE_ATTRIBUTE_OFFLINE
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        reject(worker, root, "pdf", source)
    finally:
        if not set_attributes(source, 0x80):  # FILE_ATTRIBUTE_NORMAL
            raise ctypes.WinError(ctypes.get_last_error())
    print("PASS rejection and cleanup: limits, malformed files, animation, URL, junction, offline, existing output")


def suite(worker, root):
    fixtures(root)
    jpeg = check(worker, root, "jpeg", "large.jpg", (6000, 4000), output_size=(2048, 1365))
    assert jpeg < 72, f"24 MP JPEG used {jpeg:.2f} MiB; check for full-resolution intermediates"
    check(worker, root, "jpeg", "progressive.jpg", (6000, 4000), rotation=True, output_size=(1365, 2048))
    check(worker, root, "jpeg", "near-limit.jpg", (10001, 4801), output_size=bounded(10001, 4801))
    check(worker, root, "jpeg", "progressive-50mp.jpg", (10000, 5000), rotation=True,
          output_size=(1024, 2048), memory_limit=384)
    check(worker, root, "webp", "alpha.webp", (96, 64), alpha="rgba", output_size=(96, 64))
    check(worker, root, "webp", "orientation.webp", (96, 64), rotation=True, alpha="rgba", output_size=(64, 96))
    check(worker, root, "bmp", "small.bmp", (96, 64), alpha="opaque")
    check(worker, root, "bmp", "alpha.bmp", (96, 64), alpha="rgba")
    assert (root / "large.bmp").stat().st_size > 12 * MIB
    check(worker, root, "bmp", "large.bmp", (3500, 3000), output_size=bounded(3500, 3000))
    check(worker, root, "gif", "animated.gif", (96, 64), alpha="gif")
    check(worker, root, "gif", "broken-second.gif", (96, 64), alpha="gif")
    check(worker, root, "gif", "offset.gif", (128, 96), alpha="offset")
    check(worker, root, "ico", "alpha.ico", (96, 96), alpha="rgba")
    check(worker, root, "tiff", "pages.tiff", (96, 64), rotation=True, alpha="rgba", output_size=(64, 96))
    check(worker, root, "png", "alpha.png", (96, 64), alpha="rgba")
    check(worker, root, "poster", "poster.mp4", (96, 64), output_size=(96, 64))
    check(worker, root, "pdf", "single.pdf", (2400, 1500), pages=1, output_size=bounded(2400, 1500))
    check(worker, root, "pdf", "multiple.pdf", (2200, 2000), pages=2, output_size=bounded(2200, 2000))
    security_checks(worker, root)


if __name__ == "__main__":
    if os.name != "nt":
        raise SystemExit("This regression requires Windows with x64 MSVC and the Windows SDK.")
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    process_memory = kernel.K32GetProcessMemoryInfo
    process_memory.argtypes = [wintypes.HANDLE, ctypes.POINTER(MemoryCounters), wintypes.DWORD]
    process_memory.restype = wintypes.BOOL
    set_attributes = kernel.SetFileAttributesW
    set_attributes.argtypes = [wintypes.LPCWSTR, wintypes.DWORD]
    set_attributes.restype = wintypes.BOOL
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", nargs="?", type=lambda path: Path(path).resolve(strict=True),
                        help="test a packaged worker instead of building one")
    args = parser.parse_args()
    build = Path(__file__).resolve().with_name("Build-PreviewMedia.ps1")
    with tempfile.TemporaryDirectory(prefix="preview-extended-") as directory:
        root = Path(directory).resolve()
        worker = args.exe or root / "PreviewMedia.exe"
        if args.exe is None:
            subprocess.run(["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(build),
                            "-OutputFile", str(worker)], check=True)
        suite(worker, root)
