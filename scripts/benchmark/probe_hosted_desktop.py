"""Ephemeral GitHub Windows desktop capability probe; not a benchmark."""
import argparse
import ctypes as c
from ctypes import wintypes as w
import json
import os
from pathlib import Path
import subprocess
import time

from PIL import Image, ImageDraw, ImageGrab
import psutil
import win32gui
import win32process

from explorer_hotkey import explorer, select
from observe_windows import api, session, set_dpi, user

COLORS = [((245, 37, 177), (37, 231, 126)), ((44, 89, 246), (247, 135, 31))]


def wait_for(fn, limit=5):
    end = time.perf_counter() + limit
    while time.perf_counter() < end:
        result = fn()
        if result:
            return result
        time.sleep(.025)


def desktop_identity():
    open_desktop = api(user, "OpenInputDesktop", w.HANDLE, w.DWORD, w.BOOL, w.DWORD)
    desktop = open_desktop(0, False, 1)
    state = dict(session=session(os.getpid()), explorer_sessions=[
        session(p.pid) for p in psutil.process_iter(["name"]) if p.info["name"] and
        p.info["name"].casefold() == "explorer.exe"], foreground=bool(win32gui.GetForegroundWindow()))
    if not desktop:
        state["input_error"] = c.get_last_error()
        return state
    try:
        name_of = api(user, "GetUserObjectInformationW", w.BOOL, w.HANDLE, c.c_int,
                      w.LPVOID, w.DWORD, c.POINTER(w.DWORD))
        current = api(user, "GetThreadDesktop", w.HANDLE, w.DWORD)(c.windll.kernel32.GetCurrentThreadId())
        for k, h in (("input_desktop", desktop), ("runner_desktop", current)):
            buf = c.create_unicode_buffer(256)
            if name_of(h, 2, buf, c.sizeof(buf), c.byref(w.DWORD())):
                state[k] = buf.value
    finally:
        api(user, "CloseDesktop", w.BOOL, w.HANDLE)(desktop)
    return state


def package_processes(package):
    result = {}
    for p in psutil.process_iter(["exe"]):
        try:
            if p.info["exe"] and Path(p.info["exe"]).is_relative_to(package):
                result[p.pid] = p
        except (OSError, psutil.Error):
            continue
    return result


def memory(processes):
    private = working_set = 0
    for p in processes.values():
        try:
            info = p.memory_info()
        except psutil.NoSuchProcess:
            continue
        private += info.private
        working_set += info.wset
    return dict(private_bytes=private, working_set_bytes=working_set, pids=len(processes))


def match_screen(hwnd, colors, target):
    left, top, right, bottom = win32gui.GetWindowRect(hwnd)
    if min(right-left, bottom-top) < 100:
        return False
    image = ImageGrab.grab(bbox=(left, top, right, bottom), all_screens=True).convert("RGB")
    pixels = list(image.resize((80, 80), Image.Resampling.NEAREST).getdata())
    if all(sum(all(abs(a-b) <= 8 for a, b in zip(p, color)) for p in pixels) > 100 for color in colors):
        image.save(target)
        return True
    return False


def product_probe(root, package, report):
    set_dpi(-4)
    sources = root / "fixtures"
    sources.mkdir()
    for i, colors in enumerate(COLORS):
        im = Image.new("RGB", (640, 480), colors[0])
        ImageDraw.Draw(im).rectangle((320, 0, 639, 479), fill=colors[1])
        im.save(sources / f"flashpeek-probe-{i}.png")
    if any(p.info["name"] and p.info["name"].casefold() == "flashpeekhotkey.exe"
           for p in psutil.process_iter(["name"])):
        raise RuntimeError("Existing FlashPeek listener; refusing to interfere")
    path = package / "FlashPeekHotkey.exe"
    tray = subprocess.Popen([str(path)], cwd=package)
    try:
        with explorer(sources) as window:
            if not wait_for(lambda: win32gui.GetForegroundWindow() == window.HWND, 12):
                raise RuntimeError("Fixture Explorer window never became foreground")
            report["explorer"] = True
            time.sleep(2)
            if tray.poll() is not None:
                raise RuntimeError(f"Preview listener exited: {tray.returncode}")
            report["idle"] = memory(package_processes(package))
            launcher = package / "FlashPeek.exe"
            report["entry"] = "production-cli"
            report["observed_titles"] = []
            for i in range(6):
                which = i % 2
                fixture = sources / f"flashpeek-probe-{which}.png"
                if i == 0:
                    select(window, fixture)
                start = time.perf_counter()
                launch = subprocess.Popen([str(launcher), str(fixture)], cwd=package)
                report["launch_count"] += 1
                peak = {"private_bytes": 0, "working_set_bytes": 0}
                def content():
                    owned = package_processes(package)
                    for k, n in memory(owned).items():
                        if k in peak:
                            peak[k] = max(peak[k], n)
                    found = []
                    def visit(hwnd, _):
                        if win32gui.IsWindowVisible(hwnd) and win32process.GetWindowThreadProcessId(hwnd)[1] in owned:
                            title = win32gui.GetWindowText(hwnd)
                            if title not in report["observed_titles"]:
                                report["observed_titles"].append(title)
                            if fixture.name.casefold() in title.casefold():
                                found.append(hwnd)
                    win32gui.EnumWindows(visit, None)
                    for hwnd in found:
                        if match_screen(hwnd, COLORS[which], root / f"frame-{i}.png"):
                            return hwnd
                hwnd = wait_for(content)
                code = launch.wait(timeout=5)
                if not hwnd:
                    raise RuntimeError(f"Could not capture known pixels from preview {i+1}; launcher exit {code}")
                ms = (time.perf_counter() - start) * 1000
                closed = time.perf_counter()
                subprocess.run([str(launcher), "--close"], cwd=package, timeout=5, check=True)
                if not wait_for(lambda: not win32gui.IsWindow(hwnd) or not win32gui.IsWindowVisible(hwnd), 3):
                    raise RuntimeError("CLI close did not dismiss the preview")
                time.sleep(max(0, closed + .3 - time.perf_counter()))
                report["trials"].append(dict(fixture=fixture.name, pixels_verified_ms=round(ms, 1),
                                             sampled_peak=peak, after_300ms=memory(package_processes(package))))
    finally:
        if tray.poll() is None:
            try:
                subprocess.run([str(path), "--stop"], cwd=package, timeout=5, check=True)
                tray.wait(timeout=5)
            finally:
                if tray.poll() is None:
                    tray.terminate()
                    tray.wait(timeout=5)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--root", required=True, type=Path)
    p.add_argument("--package", type=lambda s: Path(s).resolve())
    a = p.parse_args()
    a.root.mkdir(exist_ok=True, parents=True)
    report = desktop_identity()
    eligible = bool(report["session"] and report.get("input_desktop", "").casefold() == "default" and
                    report.get("runner_desktop", "").casefold() == "default")
    if not a.package:
        out = dict(**report, preflight=eligible)
        (a.root / "preflight.json").write_text(json.dumps(out, indent=2), encoding="utf-8")
        print(json.dumps(out))
        if os.environ.get("GITHUB_OUTPUT"):
            with open(os.environ["GITHUB_OUTPUT"], "a", encoding="utf-8") as f:
                f.write(f"eligible={str(eligible).lower()}\n")
        return
    report.update(explorer=False, launch_count=0, trials=[])
    try:
        if not eligible:
            raise RuntimeError("Input desktop is not usable")
        product_probe(a.root, a.package, report)
        report["status"] = "tested"
    except Exception as e:
        report.update(status="blocked", error=repr(e))
    finally:
        (a.root / "probe.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
        print(json.dumps(report))


if __name__ == "__main__":
    main()
