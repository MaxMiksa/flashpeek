"""Verify Windows package icons without running any executables (requires Pillow)."""

import argparse
import ctypes as ct
from ctypes import wintypes as wt
from io import BytesIO
from pathlib import Path
import re
import struct
from zipfile import ZipFile

from PIL import Image

RT_ICON, RT_GROUP_ICON = 3, 14
IDI_APP_ICON = 101
ICO_ENTRY = struct.Struct("<BBBBHHII")
GROUP_ENTRY = struct.Struct("<BBBBHHIH")
DIB_HEADER = struct.Struct("<IiiHHIIiiII")
SMALL_SIZES = {16, 20, 24, 32}
SIZES = SMALL_SIZES | {48, 64, 128, 256}
BADGE = (0x4C, 0x67, 0xB8)
GLYPH = (0xF5, 0xF7, 0xFF)
NATIVE = ("FlashPeek.exe", "FlashPeekHotkey.exe", "FlashPeekMedia.exe")
MANAGED = ("FlashPeekRequestHost.exe", "FlashPeekUpdater.exe")


def require(condition, message):
    if not condition:
        raise SystemExit(message)


def frames_from_ico(data):
    reserved, kind, count = struct.unpack_from("<HHH", data)
    require(reserved == 0 and kind == 1 and count > 0, "Invalid ICO header")
    frames = {}
    for i in range(count):
        w, h, colors, reserved, planes, bpp, length, offset = ICO_ENTRY.unpack_from(data, 6 + i * ICO_ENTRY.size)
        require((colors, reserved, planes, bpp) == (0, 0, 1, 32), "Expected a 32-bit ICO frame")
        require(6 + count * ICO_ENTRY.size <= offset and 0 < length <= len(data) - offset,
                "ICO frame extends outside the image data")
        frames[w or 256, h or 256] = data[offset:offset + length]
    require(len(frames) == count, "Duplicate ICO dimensions")
    return frames


def read_dib_frame(data, size, label):
    w, h = size
    stride = ((w + 31) // 32) * 4
    mask_offset = DIB_HEADER.size + w * h * 4
    require(len(data) == mask_offset + stride * h, f"{label}: invalid DIB or AND mask length")
    header_size, width, height, planes, bits, compression, *_ = DIB_HEADER.unpack_from(data)
    require((header_size, width, height, planes, bits, compression) == (40, w, 2 * h, 1, 32, 0),
            f"{label}: expected an uncompressed 32-bit DIB")
    pixels = bytearray()
    for y in range(h):
        row = h - 1 - y
        for x in range(w):
            offset = DIB_HEADER.size + (row * w + x) * 4
            b, g, r, a = data[offset:offset + 4]
            masked = bool(data[mask_offset + row * stride + x // 8] & (0x80 >> (x % 8)))
            require(masked == (a == 0), f"{label}: AND mask does not match alpha")
            pixels.extend((r, g, b, a))
    return Image.frombytes("RGBA", size, bytes(pixels))


def read_png_frame(data, size, label):
    with Image.open(BytesIO(data)) as image:
        require(image.format == "PNG" and image.size == size and image.mode == "RGBA",
                f"{label}: invalid RGBA PNG frame")
        return image.copy()


def luminance(rgb):
    srgb = (c / 255 for c in rgb)
    linear = [c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4 for c in srgb]
    return sum(c * w for c, w in zip(linear, (0.2126, 0.7152, 0.0722)))


def contrast(a, b):
    dark, light = sorted((luminance(a), luminance(b)))
    return (light + 0.05) / (dark + 0.05)


def verify_badge(image, label):
    w, h = image.size
    corners = ((0, 0), (w - 1, 0), (0, h - 1), (w - 1, h - 1))
    require(all(image.getpixel(point)[3] == 0 for point in corners), f"{label}: corners are not transparent")
    require((*BADGE, 255) in {color for _, color in image.getcolors(w * h)},
            f"{label}: missing opaque badge behind the glyph")
    inner = image.crop((w // 4, h // 4, 3 * w // 4, 3 * h // 4))
    ink = {color for _, color in inner.getcolors(w * h)}
    require(any(a == 255 and contrast((r, g, b), BADGE) >= 3
                for r, g, b, a in ink), f"{label}: eye is missing or too faint")
    if w == 256:
        require((*GLYPH, 255) in ink, f"{label}: unexpected eye color")


def frame_groups(exe, group_id=None):
    kernel = ct.WinDLL("kernel32", use_last_error=True)
    callback_type = ct.WINFUNCTYPE(wt.BOOL, wt.HMODULE, ct.c_void_p, ct.c_void_p, ct.c_ssize_t)
    signatures = (
        ("LoadLibraryExW", (wt.LPCWSTR, wt.HANDLE, wt.DWORD), wt.HMODULE),
        ("EnumResourceNamesW", (wt.HMODULE, ct.c_void_p, callback_type, ct.c_ssize_t), wt.BOOL),
        ("FindResourceW", (wt.HMODULE, ct.c_void_p, ct.c_void_p), wt.HANDLE),
        ("SizeofResource", (wt.HMODULE, wt.HANDLE), wt.DWORD),
        ("LoadResource", (wt.HMODULE, wt.HANDLE), wt.HANDLE),
        ("LockResource", (wt.HANDLE,), ct.c_void_p),
        ("FreeLibrary", (wt.HMODULE,), wt.BOOL),
    )
    for name, argtypes, restype in signatures:
        function = getattr(kernel, name)
        function.argtypes, function.restype = argtypes, restype

    # AS_DATAFILE | AS_IMAGE_RESOURCE: inspect resources without executing the PE.
    module = kernel.LoadLibraryExW(str(exe.resolve()), None, 0x22)
    require(module, f"Cannot map {exe}")

    def read(kind, name):
        resource = kernel.FindResourceW(module, name, kind)
        require(resource, f"{exe.name}: missing resource {kind}/{name}")
        contents = kernel.LockResource(kernel.LoadResource(module, resource))
        require(contents, f"{exe.name}: unreadable resource {kind}/{name}")
        return ct.string_at(contents, kernel.SizeofResource(module, resource))

    names = []

    @callback_type
    def record(_module, _kind, name, _parameter):
        names.append(name if name <= 0xFFFF else ct.c_wchar_p(ct.wstring_at(name)))
        return True

    try:
        if group_id is not None:
            names.append(group_id)
        else:
            kernel.EnumResourceNamesW(module, RT_GROUP_ICON, record, 0)
        groups = []
        for name in names:
            group = read(RT_GROUP_ICON, name)
            reserved, kind, count = struct.unpack_from("<HHH", group)
            require(reserved == 0 and kind == 1 and count > 0, f"{exe.name}: invalid icon group")
            frames = {}
            for i in range(count):
                w, h, _, _, _, _, length, icon_id = GROUP_ENTRY.unpack_from(group, 6 + i * GROUP_ENTRY.size)
                contents = read(RT_ICON, icon_id)
                require(len(contents) == length, f"{exe.name}: invalid icon frame length")
                frames[w or 256, h or 256] = contents
            groups.append(frames)
        return groups
    finally:
        kernel.FreeLibrary(module)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="Build-Preview.ps1 output directory")
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    assets = root / "assets" / "icons"
    product = args.output / "FlashPeek"
    ico = (assets / "preview.ico").read_bytes()
    frames = frames_from_ico(ico)
    require(set(frames) == {(size, size) for size in SIZES}, "preview.ico: unexpected icon dimensions")
    require(frames[256, 256] == (assets / "preview-256.png").read_bytes(),
            "preview.ico: 256px frame differs from the runner's source PNG")
    for background in ((0x20,) * 3, (0xF3,) * 3):
        ratio = contrast(BADGE, background)
        require(ratio >= 3, f"Badge contrast on {background} is only {ratio:.2f}:1")
        print(f"Badge contrast on {background}: {ratio:.2f}:1")
    for size, data in frames.items():
        label = f"preview.ico {size[0]}px"
        read = read_dib_frame if size[0] in SMALL_SIZES else read_png_frame
        verify_badge(read(data, size, label), label)

    runner = "FlashPeek.Runner.exe"
    runner_icon = (product / "nsh" / "icon.ico").read_bytes()
    require(runner_icon == (product / "nsh-independent" / "icon.ico").read_bytes(),
            "Independent and normal preview windows use different icons")
    runner_frames = frames_from_ico(runner_icon)
    require(read_png_frame(runner_frames[256, 256], (256, 256), "runner").tobytes() ==
            read_png_frame(frames[256, 256], (256, 256), "app").tobytes(),
            "Runner icon is not based on the same 256px source")
    for exe in (*NATIVE, *MANAGED, runner):
        actual = frame_groups(product / exe, IDI_APP_ICON if exe in NATIVE else None)
        expected = runner_frames if exe == runner else frames
        require(expected in actual, f"{exe}: embedded icon differs from the package icon")
        print(f"{exe}: verified {len(expected)} embedded frames")

    with ZipFile(args.output / "FlashPeek.zip") as archive:
        entries = [name for name in archive.namelist() if Path(name).name == "FlashPeek.exe"]
        require(len(entries) == 1, "ZIP has no unique FlashPeek.exe")
        prefix = entries[0][:-len("FlashPeek.exe")]
        require((product / "preview.ico").read_bytes() == ico, "Unpacked portable icon differs")
        member = prefix + "preview.ico"
        require(archive.namelist().count(member) == 1 and archive.read(member) == ico,
                "ZIP icon missing, duplicated, or different")
    iss = (args.output / "FlashPeek.iss").read_text(encoding="utf-8-sig")
    sections = dict(re.findall(r"^\[(\w+)\]\n(.*?)(?=^\[|\Z)", iss, re.M | re.S))
    for line in (r"SetupIconFile=FlashPeek\preview.ico", r"UninstallDisplayIcon={app}\preview.ico"):
        require(line in sections["Setup"].splitlines(), f"FlashPeek.iss: missing {line}")
    require(r'IconFilename: "{app}\preview.ico"' in sections["Icons"], "Start shortcut uses a different icon")
    print("Portable directory, ZIP, and installer icon references verified")
    setup = args.output / "FlashPeek-Setup.exe"
    if setup.is_file():
        require(frames in frame_groups(setup), f"{setup.name}: embedded icon differs from the package icon")
        print(f"{setup.name}: verified {len(frames)} embedded frames")


if __name__ == "__main__":
    main()
