"""Local foreground measurement. Run only with exclusive use of the interactive desktop."""
import argparse
import ctypes
import json
import mmap
import os
import random
import struct
import subprocess
import time
import uuid
from contextlib import contextmanager
import psutil
import win32api
import win32con
import win32gui as gui
import win32process
from explorer_hotkey import explorer, select
from prepare_space_trace import LAB, ROOT, FIELDS, TAG

SIZE = len(FIELDS) * 8
CAPTURE = LAB / "capture/BenchCapture.exe"
EXE = LAB / "bin/SpaceProbe.exe"


def ticks():
    q = ctypes.c_longlong()
    ctypes.windll.kernel32.QueryPerformanceCounter(ctypes.byref(q))
    return q.value


def win32gui_info():
    from ctypes import wintypes as wt
    class GuiInfo(ctypes.Structure):
        _fields_ = [("size",wt.DWORD),("flags",wt.DWORD)] + [
            (name, wt.HWND) for name in ("active","focus","capture","menu","move","caret")
        ] + [("rect",wt.RECT)]
    info = GuiInfo()
    info.size = ctypes.sizeof(info)
    if ctypes.windll.user32.GetGUIThreadInfo(0,ctypes.byref(info)):
        return info.focus


def owner(hwnd):
    return win32process.GetWindowThreadProcessId(hwnd)[1] if hwnd else None


@contextmanager
def resident(exe=EXE):
    name = "Local\\SpaceTrace" + uuid.uuid4().hex
    with mmap.mmap(-1, SIZE, tagname=name) as trace:
        proc = subprocess.Popen([exe, "--resident"], env=dict(os.environ, FP_TRACE_MAP=name))
        try:
            time.sleep(.6)
            if proc.poll() is not None:
                raise RuntimeError("Trace process failed to start")
            yield proc, trace
        finally:
            def close(hwnd, _):
                if owner(hwnd) == proc.pid and gui.GetClassName(hwnd) == "FlashPeek.Native.Tray":
                    gui.PostMessage(hwnd, win32con.WM_CLOSE, 0, 0)
                return True
            gui.EnumWindows(close, None)
            try:
                proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                proc.terminate()


def trial(proc, trace, window, path, hold):
    select(window, path)
    time.sleep(.08)
    trace[:] = bytes(SIZE)
    with subprocess.Popen([CAPTURE, "--watch-exe", EXE.name, "2000"], stdout=subprocess.PIPE,
                          creationflags=subprocess.CREATE_NO_WINDOW) as watcher:
        if watcher.stdout.readline().strip() != b"READY":
            raise RuntimeError("No screen capture")
        if (gui.GetForegroundWindow() != window.HWND or proc.poll() is not None or
                any(win32api.GetAsyncKeyState(k) < 0 for k in (16,17,18,32,91,92))):
            watcher.terminate()
            raise RuntimeError("Foreground or keyboard changed")
        trigger = ticks()
        win32api.keybd_event(32, 57, 0, TAG)
        try:
            if hold:
                time.sleep(hold / 1000)
        finally:
            release = ticks()
            win32api.keybd_event(32, 57, 2, TAG)
        result = json.loads(watcher.communicate(timeout=5)[0].strip())
    deadline = time.monotonic() + 4
    while True:
        t = dict(zip(FIELDS, struct.unpack("<" + "q"*len(FIELDS), trace[:])))
        if not t["asyncType"] or t["asyncEnd"] or time.monotonic() >= deadline:
            break
        time.sleep(.02)
    hwnd = gui.GetForegroundWindow()
    result.update(t, trigger=trigger, release=release, name=path.name, size=path.stat().st_size,
                  focused=owner(hwnd)==proc.pid, titleOK=path.name in gui.GetWindowText(hwnd))
    info = win32gui_info()
    result["keyboardFocus"] = bool(info and gui.GetAncestor(info, 2) == hwnd)
    result["privateMiB"] = round(psutil.Process(proc.pid).memory_info().private / 1048576, 3)
    if result["focused"]:
        gui.PostMessage(hwnd, win32con.WM_CLOSE, 0, 0)
        for _ in range(100):
            if gui.GetForegroundWindow() == window.HWND and not gui.IsWindowVisible(hwnd):
                break
            time.sleep(.01)
    return result


def run():
    parser = argparse.ArgumentParser()
    parser.add_argument("--name", required=True)
    parser.add_argument("--rounds", type=int, choices=range(1,41), default=3)
    parser.add_argument("--hold", type=int, choices=range(0,251), default=0, metavar="MS")
    parser.add_argument("--only", nargs="*")
    parser.add_argument("--baseline", action="store_true")
    parser.add_argument("--single-source-aliases", action="store_true")
    args = parser.parse_args()
    ctypes.windll.user32.SetProcessDPIAware()
    rng = random.Random(310)
    exe = LAB / "baseline" / EXE.name if args.baseline else EXE
    with (LAB / (args.name + ".jsonl")).open("x",encoding="utf8") as output, resident(exe) as (proc, trace):
        for root in [LAB / "fixtures", ROOT / "test-data"]:
            if not root.is_dir():
                continue
            files = sorted(p for p in root.iterdir() if p.suffix.lower() not in (".html",".htm")
                           and not p.name.startswith(("switch-", "video-source", "00-dataset"))
                           and (not args.only or p.name in args.only))
            if not files:
                continue
            with explorer(root) as window:
                time.sleep(.65)
                for i in range(args.rounds):
                    rng.shuffle(files)
                    for path in files:
                        if args.single_source_aliases and i and path.name.startswith("source."):
                            continue
                        row = trial(proc,trace,window,path,args.hold)
                        row["round"] = i
                        print(json.dumps(row), file=output, flush=True)
                        if not row["done"] or not row["focused"]:
                            raise RuntimeError(row)
                        time.sleep(.055)
            # Shell.Windows can briefly retain disconnected objects after Quit().
            time.sleep(.6)


if __name__ == "__main__":
    run()
