"""Opt-in real Windows desktop test. Use an idle desktop; requires pywinauto, pywin32 and psutil."""
import argparse
import ctypes as ct
from ctypes import wintypes as wt
from pathlib import Path
import subprocess
import tempfile
import time

import psutil
import win32api
import win32gui
import win32process
from pywinauto import Desktop, mouse
from pywinauto.keyboard import send_keys


class GuiInfo(ct.Structure):
    _fields_ = [("size", wt.DWORD), ("flags", wt.DWORD)] + [
        (name, wt.HWND) for name in ("active", "focus", "capture", "menu", "move", "caret")
    ] + [("rect", wt.RECT)]


def until(probe, why, seconds=5):
    stop = time.monotonic() + seconds
    while time.monotonic() < stop:
        result = probe()
        if result:
            return result
        time.sleep(.025)
    raise AssertionError(why)


def run(exe):
    cursor = wt.POINT()
    if not ct.windll.user32.GetCursorPos(ct.byref(cursor)):
        raise RuntimeError("An active Windows input desktop is required to verify keyboard focus.")
    runner = exe.with_name("FlashPeek.Runner.exe")
    native = not runner.is_file()
    if native:
        runner = exe
    with tempfile.TemporaryDirectory(prefix="FlashPeek-focus-") as directory:
        root = Path(directory)
        token = root.name
        folder = root / ("B-" + token)
        folder.mkdir()
        leaf = folder / ("C-" + token + ".md")
        leaf.write_text("# Focus test", encoding="utf8")
        a, b, c = [root / (s + token + ".md") for s in ("A-", "B-", "C-")]
        a.write_text("[Open B](" + b.name + ")", encoding="utf8")
        b.write_text("[Open C](" + c.name + ")", encoding="utf8")
        c.write_text("# Read only", encoding="utf8")

        def windows():
            found = {}
            def visit(hwnd, _):
                if not win32gui.IsWindowVisible(hwnd):
                    return
                title = win32gui.GetWindowText(hwnd)
                if token not in title or not title.endswith(" — FlashPeek"):
                    return
                pid = win32process.GetWindowThreadProcessId(hwnd)[1]
                try:
                    if Path(psutil.Process(pid).exe()) == runner:
                        found[hwnd] = title.rsplit(" — FlashPeek", 1)[0]
                except (psutil.NoSuchProcess, psutil.AccessDenied):
                    pass
            win32gui.EnumWindows(visit, None)
            return found

        def focused(hwnd):
            info = GuiInfo()
            info.size = ct.sizeof(info)
            ct.windll.user32.GetGUIThreadInfo(0, ct.byref(info))
            return (win32gui.GetForegroundWindow() == hwnd and info.focus and
                    ct.windll.user32.GetAncestor(info.focus, 2) == hwnd)

        def receive(path, setup=False):
            hwnd = until(lambda: next((h for h,n in windows().items() if n == path.name), 0), "missing " + path.name)
            if setup and not focused(hwnd):
                # The CLI is launched by the test harness, not by the foreground user.
                w = Desktop(backend="uia").window(handle=hwnd)
                w.set_focus()
                rect = w.rectangle()
                xy = (rect.left + 36, rect.top + 20)
                assert ct.windll.user32.GetAncestor(win32gui.WindowFromPoint(xy), 2) == hwnd, "test root covered"
                mouse.click(coords=xy)
            until(lambda: focused(hwnd), "visible but no keyboard focus: " + path.name, 2)
            return hwnd

        def click(hwnd, name):
            def element():
                for el in Desktop(backend="uia").window(handle=hwnd).wrapper_object().descendants():
                    if el.element_info.control_type in ("Button", "Text") and el.element_info.name.endswith(name):
                        return el
            rect = until(element, "missing click target " + name).rectangle()
            xy = (rect.left + 15, (rect.top + rect.bottom) // 2)
            assert focused(hwnd) and ct.windll.user32.GetAncestor(win32gui.WindowFromPoint(xy), 2) == hwnd, "test window covered"
            mouse.click(coords=xy)

        def press(hwnd, key):
            assert focused(hwnd), "will not send keys to another application"
            send_keys("{" + key + "}")

        def fullscreen():
            wide = root / ("Wide-" + token + ".md")
            columns = 12
            wide.write_text("|" + " Column |" * columns + "\n|" + " --- |" * columns + "\n" +
                            ("|" + " Long cell with several words |" * columns + "\n") * 100, encoding="utf8")
            language = [] if native else ["--lang", "en"]
            subprocess.Popen([str(exe), "--new-window", "--read-only", *language, "--", str(wide)])
            window = receive(wide, setup=True)
            bounds = win32gui.GetWindowRect(window)
            monitor = win32api.GetMonitorInfo(win32api.MonitorFromWindow(window, 2))["Monitor"]
            assert bounds[2] - bounds[0] <= (monitor[2] - monitor[0]) * .8 + 2, "opening width exceeded 80%"
            assert bounds[3] - bounds[1] <= (monitor[3] - monitor[1]) * .8 + 2, "opening height exceeded 80%"
            assert focused(window), "will not send Alt+Enter to another application"
            send_keys("%{ENTER}")
            until(lambda: win32gui.GetWindowRect(window) == monitor and focused(window), "Alt+Enter did not focus full screen")
            if native:
                # GDI chrome isn't exposed as UIA descendants. Focus its
                # actual buttons: first action -> Close -> Fullscreen.
                send_keys("{TAB}+{TAB}+{TAB}{ENTER}")
            else:
                click(window, "Exit full screen")
            until(lambda: win32gui.GetWindowRect(window) == bounds and focused(window), "full-screen button did not restore frame/focus")
            press(window, "ESC")
            until(lambda: window not in windows(), "Escape did not dismiss restored window")
            print("Alt+Enter: opening cap, full-screen bounds, restore button and keyboard focus verified", flush=True)

        def native_folders():
            # The C++ renderer uses one HWND and a folder back stack.
            for key in ("SPACE", "ESC", "BACKSPACE"):
                subprocess.Popen([str(exe), "--new-window", "--read-only", "--", str(root)])
                hwnd = receive(root, setup=True)
                for target in (folder, leaf):
                    press(hwnd, "HOME")
                    press(hwnd, "ENTER")
                    until(lambda: windows().get(hwnd) == target.name and focused(hwnd),
                          "child path didn't retain keyboard focus: " + target.name)
                for target in (folder, root):
                    press(hwnd, key)
                    until(lambda: windows().get(hwnd) == target.name and focused(hwnd),
                          "back missed direct parent: " + target.name)
                press(hwnd, key if key != "BACKSPACE" else "ESC")
                until(lambda: hwnd not in windows(), "root didn't close")
                print(key + ": native A -> B -> C -> B -> A, foreground and keyboard target verified", flush=True)

        try:
            if native:
                native_folders()
                fullscreen()
                return
            for paths, labels, key in [
                ((root, folder, leaf), (folder.name, leaf.name), "SPACE"),
                ((a, b, c), ("Open B", "Open C"), "ESC"),
                ((root, folder, leaf), (folder.name, leaf.name), "BACKSPACE"),
            ]:
                subprocess.Popen([str(exe), "--new-window", "--read-only", "--", str(paths[0])])
                first = receive(paths[0], setup=True)
                click(first, labels[0])
                second = receive(paths[1])
                click(second, labels[1])
                third = receive(paths[2])  # No click or focus API on the new window.
                for current, parent in [(third, second), (second, first), (first, None)]:
                    press(current, key)
                    until(lambda: current not in windows(), "key did not close exactly the active level: " + key)
                    if parent:
                        until(lambda: focused(parent), "return missed direct parent: " + key)
                assert not windows()
                print(key + ": A -> B -> C -> B -> A, foreground and keyboard target verified", flush=True)
            fullscreen()
        finally:
            for hwnd in windows():
                win32gui.PostMessage(hwnd, 0x10, 0, 0)  # WM_CLOSE, our own read-only fixtures only.
            until(lambda: not windows(), "could not close test windows")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("launcher", type=Path)
    run(parser.parse_args().launcher.resolve())
