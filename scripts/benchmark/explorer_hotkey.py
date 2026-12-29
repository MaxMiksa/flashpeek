"""Measure a resident previewer's Space/Esc flow with synthetic Explorer fixtures."""
import argparse
from collections import Counter
from contextlib import contextmanager
import json
from pathlib import Path
import random
import subprocess
import time

from PIL import ImageGrab
import psutil
import win32api
import win32con
import win32gui
import win32process
from win32com.client import Dispatch

from observe_windows import set_dpi
from run import original_tray, windows_info


FILES = (
    "small.txt", "code.ts", "reading.md", "table.md", "log-32m.log",
    "large.png", "oversize.jpg", "document.pdf", "video-4k.mp4",
    "video-playback.mp4", "slides.pptx", "folder-overview", "archive.zip",
)
POLL, TIMEOUT, HOLD = .025, 2.2, .85


@contextmanager
def explorer(root):
    shell = Dispatch("Shell.Application")
    # A just-closed Explorer can remain in ShellWindows after HWND stops
    # answering. Retry the entire snapshot, never omit a user's existing view.
    import pywintypes
    for attempt in range(21):
        try:
            existing = {w.HWND for w in shell.Windows()}
            break
        except pywintypes.com_error:
            if attempt == 20:
                raise
            time.sleep(.1)
    previous = win32gui.GetForegroundWindow()
    shell.Explore(str(root))
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline:
        for window in shell.Windows():
            try:
                match = (window.HWND not in existing and
                         Path(window.Document.Folder.Self.Path) == root)
            except pywintypes.com_error:
                continue
            if match:
                try:
                    yield window
                finally:
                    window.Quit()
                    if previous and win32gui.IsWindow(previous):
                        try:
                            win32gui.SetForegroundWindow(previous)
                        except win32gui.error:
                            pass
                return
        time.sleep(.1)
    raise RuntimeError("Could not find a new Explorer window for the fixtures")


def select(window, path):
    if win32gui.GetForegroundWindow() != window.HWND:
        raise RuntimeError("The test Explorer window lost focus")
    view = window.Document
    item = view.Folder.ParseName(path.name)
    if item is None:
        raise RuntimeError(f"Fixture is not in Explorer: {path.name}")
    view.SelectItem(item, 0x1D)  # Select, deselect others, ensure visible, focus.
    deadline = time.monotonic() + 1
    while time.monotonic() < deadline:
        selected = view.SelectedItems()
        if selected.Count == 1 and Path(selected.Item(0).Path) == path:
            return
        time.sleep(POLL)
    raise RuntimeError(f"Explorer did not select {path.name}")


def key(vk, allowed_windows):
    if win32gui.GetForegroundWindow() not in allowed_windows:
        raise RuntimeError("Foreground left the test windows; no key was sent")
    if any(win32api.GetAsyncKeyState(k) < 0 for k in (
            win32con.VK_CONTROL, win32con.VK_SHIFT, win32con.VK_MENU,
            win32con.VK_LWIN, win32con.VK_RWIN)):
        raise RuntimeError("A modifier key is down; no key was sent")
    start = time.perf_counter()
    win32api.keybd_event(vk, 0, 0, 0)
    win32api.keybd_event(vk, 0, win32con.KEYEVENTF_KEYUP, 0)
    return start


def memory(proc):
    if not proc.is_running():
        raise RuntimeError("Test previewer exited unexpectedly")
    private = working = 0
    tree = [proc, *proc.children(recursive=True)]
    for member in tree:
        try:
            info = member.memory_info()
            private += info.private
            working += info.wset
        except psutil.NoSuchProcess:
            continue
    return {"private_bytes": private, "working_set_bytes": working,
            "processes": len(tree)}


def milliseconds(start):
    return round((time.perf_counter() - start) * 1000, 1)


def preview_window(pid):
    windows = []

    def collect(hwnd, _):
        if win32process.GetWindowThreadProcessId(hwnd)[1] == pid and win32gui.IsWindowVisible(hwnd):
            left, top, right, bottom = win32gui.GetWindowRect(hwnd)
            if right - left >= 100 and bottom - top >= 100:
                windows.append(hwnd)

    win32gui.EnumWindows(collect, None)
    if len(windows) > 1:
        raise RuntimeError("Multiple visible previewer windows; cannot identify the test preview")
    return next(iter(windows), None)


def measure(proc, hwnd, path, capture, after):
    if preview_window(proc.pid):
        raise RuntimeError("Previewer already has a visible window before Space")
    peak = Counter(memory(proc))
    samples = 0
    window = None
    visible_ms = None
    title_ms = None
    start = key(win32con.VK_SPACE, {hwnd})
    deadline = start + TIMEOUT
    while (tick := time.perf_counter()) < deadline:
        if window is None:
            window = preview_window(proc.pid)
            if window:
                visible_ms = milliseconds(start)
                deadline = tick + HOLD
        if window and title_ms is None and path.name.casefold() in win32gui.GetWindowText(window).casefold():
            title_ms = milliseconds(start)
        peak |= Counter(memory(proc))
        samples += 1
        time.sleep(max(0, min(deadline, tick + POLL) - time.perf_counter()))
    title, snapshot = None, None
    if window:
        title = win32gui.GetWindowText(window)
        if capture:
            try:
                ImageGrab.grab(window=window).save(capture)
                snapshot = capture.name
            except OSError:
                pass
    fg = win32gui.GetForegroundWindow()
    allowed = {hwnd, window}
    if fg and win32process.GetWindowThreadProcessId(fg)[1] == proc.pid:
        allowed.add(fg)
    closed = key(win32con.VK_ESCAPE, allowed)
    hide_ms = None
    while time.perf_counter() < closed + .30:
        if window and not win32gui.IsWindowVisible(window) and hide_ms is None:
            hide_ms = milliseconds(closed)
        time.sleep(POLL)
    row = dict(status="visible" if window else "timeout", title=title,
               visible_ms=visible_ms, title_ms=title_ms, samples=samples, capture=snapshot, hide_ms=hide_ms,
               after_300ms=memory(proc), **{f"peak_{k}": v for k, v in peak.items()})
    if after:
        time.sleep(max(0, closed + after - time.perf_counter()))
        row["after_2000ms"] = memory(proc)
    if preview_window(proc.pid):
        raise RuntimeError(f"Esc did not dismiss the test preview: {path.name}")
    return row


def run(args):
    if not args.exe.is_file() or not args.fixtures.is_dir():
        raise ValueError("Pass an existing previewer executable and fixture folder")
    files = [args.fixtures / name for name in args.files]
    for path in files:
        if not path.is_dir():
            path.read_bytes()  # Warm the OS file cache, not the viewer.
    if args.captures:
        args.captures.mkdir(parents=True, exist_ok=True)
    if any(p.info["name"].casefold() == args.exe.name.casefold()
           for p in psutil.process_iter(["name"]) if p.info["name"]):
        raise RuntimeError("Close other instances of the test previewer first")

    set_dpi(-4)
    rng = random.Random(60317)
    with args.output.open("x", encoding="utf-8") as output:
        def emit(**row):
            line = json.dumps(row, ensure_ascii=True)
            print(line, file=output, flush=True)
            print(line, flush=True)

        emit(type="run", app=args.label, time=time.strftime("%Y-%m-%dT%H:%M:%S%z"),
             windows=windows_info(), memory_bytes=psutil.virtual_memory().total,
             poll_ms=POLL * 1000, hold_s=HOLD, timeout_s=TIMEOUT, trials=args.trials,
             file_bytes={p.name: p.stat().st_size for p in files if p.is_file()})
        with original_tray(), explorer(args.fixtures) as window:
            print("Focus the new Explorer fixtures window to start.", flush=True)
            deadline = time.monotonic() + 30
            while win32gui.GetForegroundWindow() != window.HWND:
                if time.monotonic() >= deadline:
                    raise RuntimeError("The test Explorer window did not receive focus")
                time.sleep(.1)
            for trial in range(1, args.trials + 1):
                child = subprocess.Popen([str(args.exe)], cwd=args.exe.parent)
                try:
                    proc = psutil.Process(child.pid)
                    time.sleep(2.5)
                    idle = []
                    for _ in range(5):
                        idle.append(memory(proc))
                        time.sleep(.10)
                    emit(app=args.label, lane="idle", trial=trial, idle=idle)
                    order = files.copy()
                    rng.shuffle(order)
                    for path in order:
                        select(window, path)
                        capture = args.captures / f"{path.name}.png" if args.captures and trial == 1 else None
                        emit(app=args.label, lane="resident-open", trial=trial, fixture=path.name,
                             **measure(proc, window.HWND, path, capture, after=2 if path.name == "small.txt" else 0))
                        if path.name == "small.txt":
                            select(window, path)
                            emit(app=args.label, lane="reopen", trial=trial, fixture=path.name,
                                 **measure(proc, window.HWND, path, None, after=0))
                finally:
                    # End only the process started by this test, after natural close was measured.
                    child.terminate()
                    child.wait(timeout=5)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    for arg in ("exe", "fixtures", "output"):
        cli.add_argument(f"--{arg}", required=True, type=lambda value: Path(value).resolve())
    cli.add_argument("--label", required=True)
    cli.add_argument("--captures", type=Path)
    cli.add_argument("--trials", type=int, default=5)
    cli.add_argument("--files", nargs="+", choices=FILES, default=FILES)
    args = cli.parse_args()
    if args.trials < 1:
        cli.error("--trials must be positive")
    run(args)
