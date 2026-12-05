"""Opt-in packaged presentation regression. Run from a foreground terminal on
an unlocked Windows desktop. Requires pywin32, psutil and pywinauto.

CLI tests a cold open and immediate standby reuse. --explorer instead uses an
already-running listener from the supplied package and one physical Space press.
The harness never activates a preview, starts/stops a listener, or writes settings.
"""

import argparse
import ctypes as ct
from ctypes import wintypes as w
import json
import os
from pathlib import Path
import platform
import stat
import subprocess
import tempfile
import time


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--run-desktop", action="store_true", required=True,
                        help="opt in to real desktop input")
    parser.add_argument("--explorer", action="store_true",
                        help="use Explorer and the supplied package's already-running listener")
    parser.add_argument("launcher", type=Path, help="packaged FlashPeek.exe")
    args = parser.parse_args()
    if platform.system() != "Windows":
        parser.error("requires Windows")
    try:
        run(args.launcher.resolve(strict=True), args.explorer)
    except (AssertionError, OSError, subprocess.SubprocessError) as error:
        parser.exit(1, f"FAIL: {error}\n")


def run(launcher, explorer_mode):
    import psutil
    import pywintypes
    import win32api
    import win32con
    import win32gui
    import win32process
    from pywinauto.keyboard import send_keys

    from benchmark.observe_windows import api, kernel, session, user

    runner = launcher.with_name("FlashPeek.Runner.exe")
    listener = launcher.with_name("FlashPeekHotkey.exe")
    assert launcher.name.lower() == "flashpeek.exe" and runner.is_file(), "pass a complete packaged FlashPeek.exe"

    class GuiInfo(ct.Structure):
        _fields_ = [("size", w.DWORD), ("flags", w.DWORD)] + [
            (name, w.HWND) for name in ("active", "focus", "capture", "menu", "move", "caret")
        ] + [("rect", w.RECT)]

    gui_info = api(user, "GetGUIThreadInfo", w.BOOL, w.DWORD, ct.POINTER(GuiInfo))
    ancestor = api(user, "GetAncestor", w.HWND, w.HWND, w.UINT)
    open_input = api(user, "OpenInputDesktop", w.HANDLE, w.DWORD, w.BOOL, w.DWORD)
    close_desktop = api(user, "CloseDesktop", w.BOOL, w.HANDLE)
    thread_desktop = api(user, "GetThreadDesktop", w.HANDLE, w.DWORD)
    station = api(user, "GetProcessWindowStation", w.HANDLE)
    object_info = api(user, "GetUserObjectInformationW", w.BOOL, w.HANDLE, ct.c_int,
                      w.LPVOID, w.DWORD, ct.POINTER(w.DWORD))
    thread_id = api(kernel, "GetCurrentThreadId", w.DWORD)
    dwm_attr = api(ct.WinDLL("dwmapi"), "DwmGetWindowAttribute",
                   ct.c_long, w.HWND, w.DWORD, w.LPVOID, w.DWORD)

    def desktop_name(handle):
        name = ct.create_unicode_buffer(128)
        size = w.DWORD()
        return name.value if handle and object_info(handle, 2, name, ct.sizeof(name), ct.byref(size)) else ""

    own_session = session(os.getpid())
    desktop = open_input(0, False, 1)  # DESKTOP_READOBJECTS
    try:
        assert own_session and desktop_name(station()).casefold() == "winsta0" and (
            desktop_name(desktop).casefold() == desktop_name(thread_desktop(thread_id())).casefold() == "default"
        ), "run from the unlocked interactive WinSta0\\Default desktop, not a service/headless shell"
    finally:
        if desktop:
            close_desktop(desktop)

    def until(probe, why, seconds=10):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            result = probe()
            if result:
                return result
            time.sleep(.025)
        raise AssertionError(why)

    def keyboard():
        hwnd = win32gui.GetForegroundWindow()
        info = GuiInfo(size=ct.sizeof(GuiInfo))
        try:
            _, pid = win32process.GetWindowThreadProcessId(hwnd) if hwnd else (0, 0)
        except pywintypes.error:
            return {}
        focus = info.focus if hwnd and gui_info(0, ct.byref(info)) else None
        if win32gui.GetForegroundWindow() != hwnd:
            return {}
        return dict(hwnd=hwnd, pid=pid, focus=focus, root=(ancestor(focus, 2) or 0) if focus else 0)

    def focused(hwnd, keys):
        return hwnd and keys.get("hwnd") == keys.get("root") == hwnd

    def window(hwnd):
        try:
            _, pid = win32process.GetWindowThreadProcessId(hwnd)
            title = win32gui.GetWindowText(hwnd)
            rect = win32gui.GetWindowRect(hwnd)
            visible, iconic = bool(win32gui.IsWindowVisible(hwnd)), bool(win32gui.IsIconic(hwnd))
        except pywintypes.error:  # An HWND can disappear during enumeration.
            return None
        cloak = w.DWORD()
        hr = dwm_attr(hwnd, 14, ct.byref(cloak), ct.sizeof(cloak))  # DWMWA_CLOAKED
        return dict(hwnd=hwnd, pid=pid, title=title, rect=rect, visible=visible, iconic=iconic,
                    cloak=cloak.value if hr == 0 else None, dwm_hresult=f"0x{hr & 0xffffffff:08x}")

    def owner(pid):
        try:
            return Path(psutil.Process(pid).exe()).resolve()
        except (psutil.Error, OSError):
            return None

    def viewer_windows():
        rows = []

        def visit(hwnd, _):
            try:
                if win32gui.GetClassName(hwnd) != "NshWindow":
                    return
                row = window(hwnd)
                if row and owner(row["pid"]) == runner:
                    rows.append(row)
            except pywintypes.error:
                pass

        win32gui.EnumWindows(visit, None)
        return rows

    def visible_surface(row):
        x1, y1, x2, y2 = row["rect"]
        return row["visible"] and not row["iconic"] and row["cloak"] == 0 and x2 > x1 and y2 > y1

    def emit(event, **details):
        print(json.dumps(dict(event=event, **details)), flush=True)

    def processes(exe):
        return [p for p in psutil.process_iter(["name"])
                if (p.info["name"] or "").casefold() == exe.name.casefold() and session(p.pid) == own_session]

    active_runners = processes(runner)
    assert all(owner(p.pid) == runner for p in active_runners), "another package's runner is active in this session"
    if explorer_mode:
        listeners = processes(listener)
        assert len(listeners) == 1 and owner(listeners[0].pid) == listener, (
            "Explorer mode needs exactly one listener, from this package, in this session")
        assert not any(visible_surface(row) for row in viewer_windows()), "close any existing preview manually first"
    else:
        assert not active_runners, "cold CLI run requires no existing runner; wait for idle or use a clean session"

    def receive(fixture, label, seconds, command=None):
        last = {}

        def check():
            rows, keys = viewer_windows(), keyboard()
            last.update(windows=rows, keyboard=keys)
            if command and command.poll() is not None:
                raise AssertionError(f"{label}: CLI exited before presentation: {command.returncode}; {last}")
            found = [row for row in rows if fixture.name.casefold() in row["title"].casefold()
                     and visible_surface(row)]
            assert len(found) <= 1, f"{label}: multiple visible preview windows for {fixture.name}"
            return found[0] if found and focused(found[0]["hwnd"], keys) and keys["pid"] == found[0]["pid"] else None

        try:
            row = until(check, f"{label}: no visible, uncloaked and keyboard-focused preview", seconds)
        except AssertionError:
            emit("open-diagnostic", phase=label, **last)
            raise
        emit("presented", phase=label, window=row, keyboard=last["keyboard"])
        return row

    def dismiss(row, fixture, source, label):
        hwnd, pid = row["hwnd"], row["pid"]
        assert not any(win32api.GetAsyncKeyState(key) < 0 for key in (
            win32con.VK_CONTROL, win32con.VK_SHIFT, win32con.VK_MENU,
            win32con.VK_LWIN, win32con.VK_RWIN, win32con.VK_ESCAPE)), "key/modifier held; no Escape sent"
        current = window(hwnd)
        keys = keyboard()
        assert (current and current["pid"] == keys.get("pid") == pid and owner(pid) == runner
                and fixture.name.casefold() in current["title"].casefold()
                and visible_surface(current) and focused(hwnd, keys)
                and win32gui.GetForegroundWindow() == hwnd), "preview no longer owns keyboard; no Escape sent"
        send_keys("{ESC}", pause=0)
        last = {}

        def returned():
            current, keys = window(hwnd), keyboard()
            last.update(window=current, keyboard=keys)
            hidden = not win32gui.IsWindow(hwnd) or (current is not None and (
                current["pid"] != pid or not current["visible"] or current["cloak"] not in (None, 0)))
            return hidden and focused(source["hwnd"], keys) and keys["pid"] == source["pid"]

        try:
            until(returned, f"{label}: Escape did not hide the preview and return keyboard to its source", 3)
        except AssertionError:
            emit("close-diagnostic", phase=label, **last)
            raise
        emit("dismissed", phase=label, **last)

    def fixture(root, label):
        path = root / f"{root.name}-{label}.txt"
        path.write_text(f"FlashPeek presentation: {label}\n", encoding="utf-8")
        path.chmod(stat.S_IREAD)
        return path

    def cli_open(path, label, source, expected_pid=None):
        assert focused(source["hwnd"], keyboard()), "source lost focus before CLI launch"
        command = subprocess.Popen([str(launcher), "--read-only", "--wait", "--", str(path)],
                                   cwd=launcher.parent)
        row = receive(path, label, 12, command)
        if expected_pid is not None:
            assert (row["pid"], psutil.Process(row["pid"]).create_time()) == expected_pid, (
                f"{label}: immediate reopen did not reuse the cold runner")
        identity = row["pid"], psutil.Process(row["pid"]).create_time()
        dismiss(row, path, source, label)
        return command, identity

    def explorer_open(path):
        exe = (Path(os.environ["SystemRoot"]) / "explorer.exe").resolve()
        print(f"Explorer will select {path}. Click the fixture if the file list does not own focus.",
              flush=True)
        subprocess.Popen(f'"{exe}" /select,"{path}"', executable=exe)

        def file_list():
            keys = keyboard()
            hwnd = keys.get("hwnd")
            if not (focused(hwnd, keys) and owner(keys["pid"]) == exe
                    and win32gui.GetClassName(hwnd) in ("CabinetWClass", "ExploreWClass")):
                return None
            focus = keys["focus"]
            if win32gui.GetClassName(focus) not in ("DirectUIHWND", "SysListView32", "SHELLDLL_DefView"):
                return None
            while focus and focus != hwnd and win32gui.GetClassName(focus) != "SHELLDLL_DefView":
                focus = win32gui.GetParent(focus)
            # The visible result must match the unique fixture. Do not rely on
            # Shell.Application.HWND: tabbed Explorer can return a different HWND.
            return keys if focus and focus != hwnd else None

        source = until(file_list, "Explorer file list did not receive keyboard focus; click the fixture", 45)
        emit("explorer-source", keyboard=source)
        print("Press physical Space once now. Do not click the preview. Escape is sent automatically.", flush=True)
        row = receive(path, "Explorer Space", 120)
        dismiss(row, path, source, "Explorer Escape")

    with tempfile.TemporaryDirectory(prefix="FlashPeek-presentation-") as directory:
        root = Path(directory)
        try:
            if explorer_mode:
                explorer_open(fixture(root, "explorer"))
            else:
                cold_path, warm_path = fixture(root, "cold"), fixture(root, "warm")
                source = keyboard()
                assert focused(source.get("hwnd"), source), "run CLI mode from a foreground terminal"
                emit("cli-source", keyboard=source)
                cold, identity = cli_open(cold_path, "CLI cold", source)
                # Do not wait on the first CLI wrapper or sleep through the 2.5 s standby.
                warm, _ = cli_open(warm_path, "CLI warm", source, identity)
                for command in (cold, warm):
                    assert command.wait(timeout=5) == 0, f"CLI --wait returned {command.returncode}"
        finally:
            # A failing focus check can still leave a visible preview behind.
            # Ask only this package's windows for our own fixtures to close.
            names = {path.name.casefold() for path in root.glob("*.txt")}
            for row in viewer_windows():
                if any(row["title"].casefold().startswith(name + " — ") for name in names):
                    try:
                        win32gui.PostMessage(row["hwnd"], win32con.WM_CLOSE, 0, 0)
                    except pywintypes.error:
                        pass
            for path in root.glob("*.txt"):
                path.chmod(stat.S_IWRITE)


if __name__ == "__main__":
    main()
