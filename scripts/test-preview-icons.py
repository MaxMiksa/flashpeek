"""Verify Windows package icons without running any executables (requires Pillow)."""

import argparse
import ctypes as ct
from ctypes import wintypes as wt
from io import BytesIO
from pathlib import Path
import struct
from zipfile import ZipFile

from PIL import Image

RT_ICON, RT_GROUP_ICON = 3, 14
IDI_APP_ICON = 101
ICO_ENTRY = struct.Struct("<BBBBHHII")
GROUP_ENTRY = struct.Struct("<BBBBHHIH")
DIB_HEADER = struct.Struct("<IiiHHIIiiII")
SIZES = {16, 24, 32, 48, 64, 128, 256}
TRAY_SIZES = {16, 20, 24, 32}
TRAY_ICONS = (
    (102, "preview-tray.ico", (0x1C, 0x27, 0x4C)),
    (103, "preview-tray-dark.ico", (0xDC, 0xE4, 0xF7)),
)
NATIVE = ("Preview.exe", "PreviewHotkey.exe", "PreviewMedia.exe")
MANAGED = ("PreviewRequestHost.exe", "PreviewUpdater.exe")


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


def verify_transparent_frame(data, size, label):
    with Image.open(BytesIO(data)) as image:
        require(image.format == "PNG" and image.size == size, f"{label}: invalid PNG frame")
        rgba = image.convert("RGBA")
        w, h = size
        corners = ((0, 0), (w - 1, 0), (0, h - 1), (w - 1, h - 1))
        require(all(rgba.getpixel(point)[3] == 0 for point in corners),
                f"{label}: expected four fully transparent corners")
        require(any(color == (0x1C, 0x27, 0x4C, 255) for _, color in rgba.getcolors(w * h)),
                f"{label}: missing opaque #1C274C foreground")
        alpha = rgba.getchannel("A")
        if w == 256:
            require(alpha.getpixel((w // 2, h // 8)) == 0,
                    f"{label}: expected clear space between brackets")
        for x in (0, w * 3 // 4):
            for y in (0, h * 3 // 4):
                _, peak = alpha.crop((x, y, x + w // 4, y + h // 4)).getextrema()
                require(0 < peak <= 128 and (w != 256 or peak == 128),
                        f"{label}: expected a 50%-opacity bracket")


def verify_tray_frame(data, size, rgb, label):
    w, h = size
    stride = ((w + 31) // 32) * 4
    mask_offset = DIB_HEADER.size + w * h * 4
    require(len(data) == mask_offset + stride * h, f"{label}: invalid DIB or AND mask length")
    header_size, width, height, planes, bits, compression, *_ = DIB_HEADER.unpack_from(data)
    require((header_size, width, height, planes, bits, compression) == (40, w, 2 * h, 1, 32, 0),
            f"{label}: expected an uncompressed 32-bit DIB")
    alphas = bytearray()
    for y in range(h):
        row = h - 1 - y
        for x in range(w):
            offset = DIB_HEADER.size + (row * w + x) * 4
            b, g, r, a = data[offset:offset + 4]
            masked = bool(data[mask_offset + row * stride + x // 8] & (0x80 >> (x % 8)))
            require(masked == (a == 0), f"{label}: AND mask does not match alpha")
            require((r, g, b) == (rgb if a else (0, 0, 0)), f"{label}: unexpected background or ink color")
            alphas.append(a)
    alpha = Image.frombytes("L", size, bytes(alphas))
    corners = ((0, 0), (w - 1, 0), (0, h - 1), (w - 1, h - 1))
    require(all(alpha.getpixel(point) == 0 for point in corners), f"{label}: corners are not transparent")
    require(alpha.getextrema() == (0, 255), f"{label}: expected transparent background and opaque eye")
    for x in (0, w * 3 // 4):
        for y in (0, h * 3 // 4):
            _, peak = alpha.crop((x, y, x + w // 4, y + h // 4)).getextrema()
            require(0 < peak <= 128, f"{label}: bracket exceeds 50% opacity or is missing")
    return bytes(alphas)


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
    product = args.output / "Preview"
    ico = (assets / "preview.ico").read_bytes()
    frames = frames_from_ico(ico)
    require(set(frames) == {(size, size) for size in SIZES}, "Unexpected icon dimensions")
    for size, data in frames.items():
        verify_transparent_frame(data, size, f"preview.ico {size[0]}px")
    require(frames[256, 256] == (assets / "preview-256.png").read_bytes(), "256px PNG differs from ICO")
    print("Standalone PNG and all seven ICO frames: transparent corners and opaque #1C274C verified")

    tray_alphas = {}
    for group_id, filename, rgb in TRAY_ICONS:
        tray = frames_from_ico((root / "windows" / "hotkey" / filename).read_bytes())
        require(set(tray) == {(size, size) for size in TRAY_SIZES}, f"{filename}: unexpected tray dimensions")
        for size, data in tray.items():
            label = f"{filename} {size[0]}px"
            alpha = verify_tray_frame(data, size, rgb, label)
            if size in frames:
                with Image.open(BytesIO(frames[size])) as image:
                    require(alpha == image.getchannel("A").tobytes(), f"{label}: differs from the eye-scan silhouette")
            require(alpha == tray_alphas.setdefault(size, alpha), f"{label}: tray silhouettes differ by theme")
        require(frame_groups(product / "PreviewHotkey.exe", group_id) == [tray],
                f"PreviewHotkey.exe: embedded icon {group_id} differs from {filename}")
        print(f"{filename}: four transparent DIB frames and embedded resource {group_id} verified")

    runner = "Preview.Runner.exe"
    runner_icon = (product / "nsh" / "icon.ico").read_bytes()
    for exe in (*NATIVE, *MANAGED, runner):
        actual = frame_groups(product / exe, IDI_APP_ICON if exe in NATIVE else None)
        expected = frames_from_ico(runner_icon) if exe == runner else frames
        require(expected in actual, f"{exe}: embedded icon differs from the package icon")
        print(f"{exe}: verified {len(expected)} embedded frames")

    require((product / "preview.ico").read_bytes() == ico, "Unpacked portable icon differs")
    with ZipFile(args.output / "Preview.zip") as archive:
        members = [name for name in archive.namelist() if Path(name).name == "preview.ico"]
        require(len(members) == 1 and archive.read(members[0]) == ico, "ZIP icon missing or different")
    lines = (args.output / "Preview.iss").read_text(encoding="utf-8-sig").splitlines()
    for line in (r"SetupIconFile=Preview\preview.ico", r"UninstallDisplayIcon={app}\preview.ico"):
        require(line in lines, f"Preview.iss: missing {line}")
    print("Portable directory, ZIP, and installer icon directives verified")
    setup = args.output / "Preview-Setup.exe"
    if setup.is_file():
        require(frames in frame_groups(setup), f"{setup.name}: embedded icon differs from the package icon")
        print(f"{setup.name}: verified {len(frames)} embedded frames")


if __name__ == "__main__":
    main()
