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
SIZES = {16, 24, 32, 48, 64, 128, 256}
TRAY_SIZES = {16, 20, 24, 32}
TRAY_ICONS = (
    (102, "preview-tray.ico", (0x1C, 0x27, 0x4C)),
    (103, "preview-tray-dark.ico", (0xDC, 0xE4, 0xF7)),
)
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


def verify_transparent_frame(data, size, rgb, label):
    with Image.open(BytesIO(data)) as image:
        require(image.format == "PNG" and image.size == size and image.mode == "RGBA",
                f"{label}: invalid RGBA PNG frame")
        w, h = size
        corners = ((0, 0), (w - 1, 0), (0, h - 1), (w - 1, h - 1))
        require(all(image.getpixel(point)[3] == 0 for point in corners),
                f"{label}: expected four fully transparent corners")
        colors = [color for _, color in image.getcolors(w * h) if color[3]]
        require((*rgb, 255) in colors and all(color[:3] == rgb for color in colors),
                f"{label}: unexpected foreground color or missing opaque eye")
        alpha = image.getchannel("A")
        if w == 256:
            require(alpha.getpixel((w // 2, h // 8)) == 0,
                    f"{label}: expected clear space between brackets")
        for x in (0, w * 3 // 4):
            for y in (0, h * 3 // 4):
                _, peak = alpha.crop((x, y, x + w // 4, y + h // 4)).getextrema()
                require(0 < peak <= 128 and (w != 256 or peak == 128),
                        f"{label}: expected a 50%-opacity bracket")
        return alpha.tobytes()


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
    product = args.output / "FlashPeek"
    icons = {name: (assets / name).read_bytes()
             for name in ("preview.ico", "preview-light.ico", "preview-dark.ico")}
    require(icons["preview.ico"] == icons["preview-light.ico"], "Default ICO differs from the light ICO")
    require((assets / "preview-256.png").read_bytes() == (assets / "preview-light-256.png").read_bytes(),
            "Default PNG differs from the light PNG")
    app_alphas = {}
    for theme, (_, _, rgb) in zip(("light", "dark"), TRAY_ICONS):
        filename = f"preview-{theme}.ico"
        themed_frames = frames_from_ico(icons[filename])
        require(set(themed_frames) == {(size, size) for size in SIZES}, f"{filename}: unexpected icon dimensions")
        require(themed_frames[256, 256] == (assets / f"preview-{theme}-256.png").read_bytes(),
                f"{filename}: 256px frame differs from the standalone PNG")
        for size, data in themed_frames.items():
            label = f"{filename} {size[0]}px"
            alpha = verify_transparent_frame(data, size, rgb, label)
            require(alpha == app_alphas.setdefault(size, alpha), f"{label}: silhouettes differ by theme")
        print(f"{filename}: seven single-color transparent PNG frames and standalone PNG verified")
    frames = frames_from_ico(icons["preview.ico"])

    tray_alphas = {}
    for group_id, filename, rgb in TRAY_ICONS:
        tray = frames_from_ico((root / "windows" / "hotkey" / filename).read_bytes())
        require(set(tray) == {(size, size) for size in TRAY_SIZES}, f"{filename}: unexpected tray dimensions")
        for size, data in tray.items():
            label = f"{filename} {size[0]}px"
            alpha = verify_tray_frame(data, size, rgb, label)
            if size in app_alphas:
                require(alpha == app_alphas[size], f"{label}: differs from the PNG silhouette")
            require(alpha == tray_alphas.setdefault(size, alpha), f"{label}: tray silhouettes differ by theme")
        require(frame_groups(product / "FlashPeekHotkey.exe", group_id) == [tray],
                f"FlashPeekHotkey.exe: embedded icon {group_id} differs from {filename}")
        print(f"{filename}: four transparent DIB frames and embedded resource {group_id} verified")

    runner = "FlashPeek.Runner.exe"
    runner_icon = (product / "nsh" / "icon.ico").read_bytes()
    for exe in (*NATIVE, *MANAGED, runner):
        actual = frame_groups(product / exe, IDI_APP_ICON if exe in NATIVE else None)
        expected = frames_from_ico(runner_icon) if exe == runner else frames
        require(expected in actual, f"{exe}: embedded icon differs from the package icon")
        print(f"{exe}: verified {len(expected)} embedded frames")

    with ZipFile(args.output / "FlashPeek.zip") as archive:
        entries = [name for name in archive.namelist() if Path(name).name == "FlashPeek.exe"]
        require(len(entries) == 1, "ZIP has no unique FlashPeek.exe")
        prefix = entries[0][:-len("FlashPeek.exe")]
        for filename, ico in icons.items():
            require((product / filename).read_bytes() == ico, f"{filename}: unpacked portable icon differs")
            member = prefix + filename
            require(archive.namelist().count(member) == 1 and archive.read(member) == ico,
                    f"{filename}: ZIP icon missing, duplicated, or different")
    iss = (args.output / "FlashPeek.iss").read_text(encoding="utf-8-sig")
    sections = dict(re.findall(r"^\[(\w+)\]\n(.*?)(?=^\[|\Z)", iss, re.M | re.S))
    for line in (r"SetupIconFile=FlashPeek\preview.ico", r"UninstallDisplayIcon={app}\preview.ico"):
        require(line in sections["Setup"].splitlines(), f"FlashPeek.iss: missing {line}")
    require(r'IconFilename: "{app}\preview.ico"' in sections["Icons"], "Start shortcut uses a different icon")
    files = sections["Files"]
    require(r'Source: "FlashPeek\*"; DestDir: "{app}"; Excludes: "install-manifest.json,\preview.ico"' in files,
            "Installer must distribute both theme ICOs without copying the portable default")
    for theme, check in (("light", "not UseDarkIcon"), ("dark", "UseDarkIcon")):
        entry = (fr'Source: "FlashPeek\preview-{theme}.ico"; DestDir: "{{app}}"; '
                 f'DestName: "preview.ico"; Flags: ignoreversion; Check: {check}')
        require(entry in files.splitlines(), f"Installer does not select the {theme} ICO")
    code = " ".join(sections["Code"].split())
    require(r"ThemeKey = 'Software\Microsoft\Windows\CurrentVersion\Themes\Personalize';" in code,
            "Installer reads the wrong theme registry key")
    require(("Result := False; "
             "if RegQueryDWordValue(HKCU, ThemeKey, 'SystemUsesLightTheme', Light) then Result := Light = 0 "
             "else if RegQueryDWordValue(HKCU, ThemeKey, 'AppsUseLightTheme', Light) then Result := Light = 0;") in code,
            "Installer must prefer the system theme, fall back to the apps theme, and default to light")
    require("DarkIcon := IsSystemDarkTheme();" in code
            and "function UseDarkIcon(): Boolean; begin Result := DarkIcon; end;" in code,
            "Installer file selection does not use the detected theme")
    print("Portable directory, ZIP, and installer theme selection verified")
    setup = args.output / "FlashPeek-Setup.exe"
    if setup.is_file():
        require(frames in frame_groups(setup), f"{setup.name}: embedded icon differs from the package icon")
        print(f"{setup.name}: verified {len(frames)} embedded frames")


if __name__ == "__main__":
    main()
