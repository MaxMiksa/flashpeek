"""Opt-in FlashPeek smoke test on an idle Windows desktop.

Requires Pillow, psutil, pywin32 and pywinauto. Opens one disposable read-only
preview, sends real keyboard input and measures rendered Markdown glyphs.
"""

import argparse
import ctypes as ct
from ctypes import wintypes as wt
from pathlib import Path
import subprocess
import tempfile
import time

from PIL import ImageGrab
import psutil
import win32api
import win32con
import win32gui
import win32process
from pywinauto import Desktop, win32structures


USER32 = ct.WinDLL("user32", use_last_error=True)
GLYPHS = 8


class GuiInfo(ct.Structure):
    _fields_ = [("size", wt.DWORD), ("flags", wt.DWORD)] + [
        (name, wt.HWND) for name in ("active", "focus", "capture", "menu", "move", "caret")
    ] + [("rect", wt.RECT)]


def api(name, result, *arguments):
    function = getattr(USER32, name)
    function.restype = result
    function.argtypes = arguments
    return function


def until(probe, reason, timeout=8):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        value = probe()
        if value:
            return value
        time.sleep(.035)
    raise AssertionError(reason() if callable(reason) else reason)


def belongs_to(hwnd, title, process):
    # Check the same process instance (not only its PID) as well as the unique title.
    try:
        return (process.is_running() and win32gui.IsWindow(hwnd)
                and win32process.GetWindowThreadProcessId(hwnd)[1] == process.pid
                and win32gui.GetWindowText(hwnd) == title)
    except (psutil.Error, win32gui.error):
        return False


def find_preview(title, runner):
    found = []

    def visit(hwnd, _):
        try:
            if not win32gui.IsWindowVisible(hwnd) or win32gui.GetWindowText(hwnd) != title:
                return
            process = psutil.Process(win32process.GetWindowThreadProcessId(hwnd)[1])
            if Path(process.exe()) == runner and belongs_to(hwnd, title, process):
                found.append((hwnd, process))
        except (psutil.Error, win32gui.error):
            pass

    win32gui.EnumWindows(visit, None)
    if len(found) > 1:
        raise AssertionError("Multiple matching fixtures; refusing to send input or close any")
    return found[0] if found else None


def focused_child(hwnd):
    data = GuiInfo()
    data.size = ct.sizeof(data)
    info = api("GetGUIThreadInfo", wt.BOOL, wt.DWORD, ct.POINTER(GuiInfo))
    root = api("GetAncestor", wt.HWND, wt.HWND, wt.UINT)
    if (win32gui.GetForegroundWindow() == hwnd and info(0, ct.byref(data))
            and data.focus and root(data.focus, 2) == hwnd):
        return data.focus


def chord(hwnd, symbol, check):
    # Use the focused thread's real key mapping rather than injecting a Unicode
    # character: FlashPeek needs to receive the Ctrl key-down shortcut.
    thread = win32process.GetWindowThreadProcessId(hwnd)[0]
    layout = api("GetKeyboardLayout", wt.HANDLE, wt.DWORD)(thread)
    mapped = api("VkKeyScanExW", ct.c_short, wt.WCHAR, wt.HANDLE)(symbol, layout)
    if mapped < 0 or mapped >> 8 not in (0, 1):
        raise AssertionError(f"Keyboard layout cannot send Ctrl+{symbol} directly")
    modifiers = (win32con.VK_CONTROL, win32con.VK_SHIFT, win32con.VK_MENU,
                 win32con.VK_LWIN, win32con.VK_RWIN)
    keys = [win32con.VK_CONTROL]
    if mapped >> 8:
        keys.append(win32con.VK_SHIFT)
    keys.append(mapped & 255)
    input_type = win32structures.INPUT
    events = (input_type * (2 * len(keys)))()
    for index, key in enumerate(keys + keys[::-1]):
        events[index].type = 1  # INPUT_KEYBOARD
        events[index].ki.wVk = key
        events[index].ki.wScan = win32api.MapVirtualKey(key, 0)
        events[index].ki.dwFlags = win32con.KEYEVENTF_KEYUP if index >= len(keys) else 0
    send = api("SendInput", wt.UINT, wt.UINT, ct.POINTER(input_type), ct.c_int)
    if any(win32api.GetAsyncKeyState(k) & 0x8000 for k in (*modifiers, keys[-1])):
        raise AssertionError("A shortcut key is already held; no input sent")
    check()  # Last check before submitting the entire chord together.
    if send(len(events), events, ct.sizeof(input_type)) != len(events):
        raise AssertionError(f"Windows did not accept Ctrl+{symbol}")


def glyph_width(image):
    """Measure the ink span of the row of H crossbars, in physical pixels."""
    image = image.convert("L")
    pixels = image.tobytes()
    width = image.width
    measurements = []
    for offset in range(0, len(pixels), width):
        row = pixels[offset:offset + width]
        background = sum(row[:4]) / 4
        runs = []
        start = None
        for x, pixel in enumerate(row):
            if abs(pixel - background) >= 80:
                if start is None:
                    start = x
            elif start is not None:
                runs.append((start, x))
                start = None
        if start is not None or len(runs) != GLYPHS or runs[0][0] < 2:
            continue
        pitch = (runs[-1][0] - runs[0][0]) / (GLYPHS - 1)
        if (pitch >= 8
                and all(pitch * .43 <= b - a <= pitch * .95 for a, b in runs)
                and all(abs(b[0] - a[0] - pitch) <= 2 for a, b in zip(runs, runs[1:]))):
            measurements.append(runs[-1][1] - runs[0][0])
    return max(measurements, default=0)


def capture_heading(hwnd):
    left, top = win32gui.ClientToScreen(hwnd, (0, 0))
    _, _, width, height = win32gui.GetClientRect(hwnd)
    dpi = api("GetDpiForWindow", wt.UINT, wt.HWND)(hwnd)
    if not dpi:
        raise AssertionError("Preview DPI unavailable")

    def px(dips):
        return round(dips * dpi / 96)

    # Exclude toolbar, borders and scrollbars. The fixture has no other text.
    x1, x2 = left + px(12), left + width - px(12)
    y1, y2 = top + px(45), top + min(height - px(4), px(146))
    if x2 <= x1 + 4 or y2 <= y1:
        return 0
    ancestor = api("GetAncestor", wt.HWND, wt.HWND, wt.UINT)
    for x in (x1, (x1 + x2) // 2, x2 - 1):
        for y in (y1, (y1 + y2) // 2, y2 - 1):
            if ancestor(win32gui.WindowFromPoint((x, y)), 2) != hwnd:
                raise AssertionError("The Markdown measurement area is covered; use an idle desktop")
    return glyph_width(ImageGrab.grab(bbox=(x1, y1, x2, y2), all_screens=True))


def measure(check, read, predicate, label):
    last = 0
    stable = None
    since = 0

    def probe():
        nonlocal last, stable, since
        check()
        last = read()
        check()
        if not last or not predicate(last):
            stable = None
            return None
        now = time.monotonic()
        if stable is None or abs(last - stable) > 1:
            stable, since = last, now
        return last if now - since >= .45 else None

    return until(probe, lambda: f"{label}: expected a stable text width; last reading={last}px")


def run(launcher):
    runner = launcher.with_name("FlashPeek.Runner.exe")
    if not launcher.is_file() or not runner.is_file():
        raise FileNotFoundError("Pass FlashPeek.exe from a complete portable or installed build")
    set_dpi = api("SetThreadDpiAwarenessContext", wt.HANDLE, wt.HANDLE)
    if not set_dpi(ct.c_void_p(-4)):  # Per-monitor aware v2, including capture coordinates.
        raise ct.WinError(ct.get_last_error())

    with tempfile.TemporaryDirectory(prefix="FlashPeek-content-zoom-") as temp:
        folder = Path(temp)
        path = folder / (folder.name + ".md")
        path.write_text("# " + "H" * GLYPHS + "\n", encoding="utf-8")
        title = path.name + " — FlashPeek"
        target = None
        try:
            launch = subprocess.Popen(
                [str(launcher), "--new-window", "--read-only", "--lang", "en", "--", str(path)]
            )

            def started():
                result = launch.poll()
                if result not in (0, None):
                    raise AssertionError(f"FlashPeek launcher exited with code {result}")
                return find_preview(title, runner)

            target = until(started, f"Missing preview for {path.name}", timeout=15)
            hwnd, process = target
            if not focused_child(hwnd) and belongs_to(hwnd, title, process):
                # The launcher may not be allowed to activate from a background shell.
                Desktop(backend="win32").window(handle=hwnd).set_focus()
            keyboard = until(lambda: focused_child(hwnd), "Fixture did not receive keyboard focus")

            def check_focus():
                if not belongs_to(hwnd, title, process) or focused_child(hwnd) != keyboard:
                    raise AssertionError("Fixture HWND, PID or keyboard target changed; input stopped")

            read = lambda: capture_heading(hwnd)
            baseline = measure(check_focus, read, lambda value: value > 0, "Opening")
            bounds = win32gui.GetWindowRect(hwnd)

            def check():
                check_focus()
                actual = win32gui.GetWindowRect(hwnd)
                if actual != bounds:
                    raise AssertionError(f"Outer Win32 bounds changed: {bounds} -> {actual}")

            print(f"Opening: ink={baseline}px, Win32 bounds={bounds}, HWND={hwnd}, "
                  f"PID={process.pid}, keyboard HWND={keyboard}", flush=True)
            for symbol, result, predicate in [
                ("=", "larger", lambda value: value >= baseline + 4),
                ("-", "opening width", lambda value: abs(value - baseline) <= 1),
                ("-", "smaller", lambda value: value <= baseline - 4),
                ("0", "opening width", lambda value: abs(value - baseline) <= 1),
            ]:
                chord(hwnd, symbol, check)
                measured = measure(check, read, predicate, f"Ctrl+{symbol} ({result})")
                print(f"Ctrl+{symbol}: ink={measured}px ({result}); bounds and keyboard unchanged",
                      flush=True)
        finally:
            if target is not None:
                hwnd, process = target
                if belongs_to(hwnd, title, process) and win32gui.IsWindowVisible(hwnd):
                    win32gui.PostMessage(hwnd, win32con.WM_CLOSE, 0, 0)
                    until(lambda: not belongs_to(hwnd, title, process)
                          or not win32gui.IsWindowVisible(hwnd), "Fixture window did not close")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--run-desktop", action="store_true", required=True,
                        help="opt in to activating the test window and sending live keyboard input")
    parser.add_argument("launcher", type=Path, help="path to FlashPeek.exe")
    args = parser.parse_args()
    run(args.launcher.resolve())
