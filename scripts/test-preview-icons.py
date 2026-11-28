"""Verify the Windows package's icon payloads without running any executables."""

import argparse
import ctypes as ct
from ctypes import wintypes as wt
from pathlib import Path
import struct
from zipfile import ZipFile

RT_ICON, RT_GROUP_ICON = 3, 14
IDI_APP_ICON = 101
PNG = b"\x89PNG\r\n\x1a\n"
ICO_ENTRY = struct.Struct("<BBBBHHII")
GROUP_ENTRY = struct.Struct("<BBBBHHIH")
SIZES = {16, 24, 32, 48, 64, 128, 256}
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
        w, h, _, _, _, _, length, offset = ICO_ENTRY.unpack_from(data, 6 + i * ICO_ENTRY.size)
        frames[w or 256, h or 256] = data[offset:offset + length]
    require(len(frames) == count, "Duplicate ICO dimensions")
    return frames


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
    assets = Path(__file__).resolve().parents[1] / "assets" / "icons"
    product = args.output / "Preview"
    ico = (assets / "preview.ico").read_bytes()
    frames = frames_from_ico(ico)
    require(set(frames) == {(size, size) for size in SIZES}, "Unexpected icon dimensions")
    for size, data in frames.items():
        require(data.startswith(PNG) and struct.unpack_from(">II", data, 16) == size,
                f"Invalid PNG frame: {size}")
    require(frames[256, 256] == (assets / "preview-256.png").read_bytes(), "256px PNG differs from ICO")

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
