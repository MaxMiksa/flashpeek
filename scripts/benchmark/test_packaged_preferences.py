"""Interactive-desktop smoke test: native launcher, NSH filesystem, then a fresh CLI runner.

Run after Prepare.ps1, with pywinauto installed, on a Windows test profile
without an existing FlashPeek preferences file. The installed tray is restored.
"""
import argparse
from contextlib import contextmanager
import ctypes as c
from ctypes import wintypes as w
import json
import os
from pathlib import Path
import shutil
from stat import FILE_ATTRIBUTE_REPARSE_POINT
import time

from pywinauto import Desktop
from pywinauto.uia_defines import NoPatternInterfaceError

from observe_windows import api, processes, set_dpi, user, viewer_window
from run import HERE, Metadata, FlashPeek, command, original_tray, pipe

post_message = api(user, "PostMessageW", w.BOOL, w.HWND, w.UINT, w.WPARAM, w.LPARAM)


def eventually(probe, failure, timeout=6):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        value = probe()
        if value:
            return value
        time.sleep(.05)
    raise AssertionError(failure)


@contextmanager
def scratch_preferences():
    local = c.create_unicode_buffer(260)
    if c.windll.shell32.SHGetFolderPathW(None, 0x1c, None, 0, local) != 0:
        raise RuntimeError("Windows LocalAppData is unavailable")
    folder = Path(local.value) / "FlashPeek"
    path = folder / "preferences.json"
    scratch = path.with_suffix(".json.test.tmp")
    lock = path.with_suffix(".json.lock")
    ui_tmp = path.with_suffix(".json.ui.tmp")
    had_folder = folder.exists()
    if folder.is_symlink() or (folder.exists() and folder.lstat().st_file_attributes & FILE_ATTRIBUTE_REPARSE_POINT):
        raise RuntimeError("Do not test against a redirected FlashPeek settings directory")
    if any(os.path.lexists(p) for p in (path, scratch, lock, ui_tmp)):
        raise RuntimeError("Use a test profile without existing FlashPeek preferences or lock files")
    try:
        yield path, scratch
    finally:
        path.unlink(missing_ok=True)
        scratch.unlink(missing_ok=True)
        ui_tmp.unlink(missing_ok=True)
        if lock.is_dir():
            lock.rmdir()
        if not had_folder and folder.is_dir() and not any(folder.iterdir()):
            folder.rmdir()


def settings(path):
    try:
        return json.loads(path.read_text(encoding="utf-8-sig"))
    except (FileNotFoundError, PermissionError):
        return {}


def window(app, fixture):
    def probe():
        live, _ = app.discover()
        pids = [p.pid for p, name in live if name == "flashpeek.runner.exe"]
        hwnd = viewer_window(pids, fixture.name)
        return (hwnd, pids) if hwnd else None

    hwnd, pids = eventually(probe, f"No production window for {fixture.name}")
    return Desktop(backend="uia").window(handle=hwnd), pids


def control(view, *names):
    def probe():
        for child in view.descendants():
            if child.element_info.name in names and child.is_visible():
                return child
        return None
    return eventually(probe, f"Missing accessibility control: {names}")


def press(element):
    try:
        element.iface_toggle.Toggle()
    except NoPatternInterfaceError:
        element.iface_invoke.Invoke()


def run(package, workspace):
    exe = package / "FlashPeek.exe"
    fixture = workspace / "fixtures" / "folder-overview"
    font = fixture.parent / "preferences-smoke.ttf"
    if os.path.lexists(font):
        raise RuntimeError("Use a benchmark workspace without a preferences-smoke.ttf fixture")
    with original_tray(), scratch_preferences() as (path, scratch), \
         pipe("pwsh", ["-NoProfile", "-File", HERE / "Observe-ProcessTitle.ps1"]) as observer, \
         pipe(workspace / "FlashPeekBenchmark.exe", [exe, fixture.parent]) as driver:
        meta = Metadata(observer)
        app = FlashPeek(exe, driver, list(processes()), meta.proc.pid)
        cli = None
        try:
            request = app.issue(file=str(fixture))
            reply = app.reply(request)
            assert reply["diagnostic"]["outcome"] == "ready", reply
            view, first = window(app, fixture)
            press(control(view, "Size", "大小"))
            sort = {"key": "size", "asc": False}
            eventually(lambda: settings(path).get("overviewSort") == sort,
                       "First-launch sort did not reach LocalAppData")
            assert app.reply(app.issue(action="close"))["result"] is True
            eventually(lambda: not any(name == "flashpeek.runner.exe" for _, name in app.discover()[0]),
                       "First runner did not exit")

            # Model the native tray updating its member between entries, with
            # a large integer that must not be rounded by the NSH writer.
            seed = {"enableFontPreview": True, "pinHeader": True, "overviewSort": sort, "future": 9007199254740993}
            scratch.write_text(json.dumps(seed), encoding="utf-8")
            os.replace(scratch, path)
            cli = command(exe, [fixture, "--lang", "en"])
            view, second = window(app, fixture)
            assert cli.wait(6) == 0, "CLI did not report opening the preview"
            assert set(first).isdisjoint(second), "Expected a new packaged Runner"
            control(view, "Size, descending")
            press(control(view, "Auto-hide top bar"))
            eventually(lambda: settings(path) == dict(seed, pinHeader=False),
                       "CLI Runner did not atomically update pinHeader while preserving the tray member")
            eventually(lambda: not any(path.with_suffix(s).exists() for s in (".json.lock", ".json.ui.tmp")),
                       "Temporary preference files were not removed")
            assert post_message(view.handle, 0x0010, 0, 0), "Could not request CLI window close"
            eventually(lambda: not any(name == "flashpeek.runner.exe" for _, name in app.discover()[0]),
                       "CLI Runner did not exit")

            # The host uses the default Windows LocalAppData path, not a
            # redirected test preference argument.
            shutil.copyfile(Path(os.environ["WINDIR"]) / "Fonts" / "segoeui.ttf", font)
            reply = app.reply(app.issue(file=str(font)))
            assert reply["diagnostic"]["outcome"] == "ready" and reply["notice"] is None, reply
            assert app.reply(app.issue(action="close"))["result"] is True
            eventually(lambda: not any(name == "flashpeek.runner.exe" for _, name in app.discover()[0]),
                       "Font preview Runner did not exit")
        finally:
            if cli is not None and cli.poll() is None:
                cli.terminate()
                cli.wait(3)
            try:
                app.reset()
            finally:
                font.unlink(missing_ok=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--package", type=lambda p: Path(p).resolve(strict=True), required=True)
    parser.add_argument("--workspace", type=lambda p: Path(p).resolve(strict=True), required=True)
    args = parser.parse_args()
    set_dpi(-4)
    os.environ.pop("FLASHPEEK_WARM_STANDBY_MS", None)
    run(args.package, args.workspace)
    print("Packaged preferences: first write, fresh CLI read, shared-document update and font backend passed.")
