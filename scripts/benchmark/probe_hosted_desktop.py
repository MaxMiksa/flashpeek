"""Ephemeral GitHub Windows desktop capability probe; not a benchmark."""
import argparse
import ctypes as c
from ctypes import wintypes as w
import json
import os
import secrets
from pathlib import Path
import subprocess
import time

from PIL import Image, ImageDraw, ImageGrab
import psutil
import win32api
import win32con
import win32gui
import win32process

from explorer_hotkey import explorer, key, select
from observe_windows import api, session, set_dpi, user
from compare_hosted_desktop import ESC_SAMPLE_MS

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


def match_screen(hwnd, colors):
    left, top, right, bottom = win32gui.GetWindowRect(hwnd)
    if min(right-left, bottom-top) < 100:
        return False
    image = ImageGrab.grab(bbox=(left, top, right, bottom), all_screens=True).convert("RGB")
    pixels = list(image.resize((80, 80), Image.Resampling.NEAREST).getdata())
    if all(sum(all(abs(a-b) <= 8 for a, b in zip(p, color)) for p in pixels) > 100 for color in colors):
        return image
    return False


def send_space(hwnd, tag):
    if win32gui.GetForegroundWindow() != hwnd:
        raise RuntimeError("Explorer lost foreground; no input sent")
    if any(win32api.GetAsyncKeyState(k) < 0 for k in (
            win32con.VK_CONTROL, win32con.VK_SHIFT, win32con.VK_MENU,
            win32con.VK_LWIN, win32con.VK_RWIN)):
        raise RuntimeError("A modifier is held; no input sent")
    start = time.perf_counter()
    win32api.keybd_event(win32con.VK_SPACE, 0x39, 0, tag)
    win32api.keybd_event(win32con.VK_SPACE, 0x39, win32con.KEYEVENTF_KEYUP, tag)
    return start


def close_viewer(hwnd, package, row, *, clock=time.perf_counter, sleep=time.sleep):
    def hidden():
        return not win32gui.IsWindow(hwnd) or not win32gui.IsWindowVisible(hwnd)

    row["close_method"] = "not-sent"
    if win32gui.GetForegroundWindow() == hwnd:
        sent = key(win32con.VK_ESCAPE, {hwnd})
        row["close_method"] = "viewer-escape"
        # The memory checkpoint is anchored to key-down, not to the hide event.
        # Do not wait for the window or send a fallback before taking the sample.
        deadline = sent + ESC_SAMPLE_MS / 1000
        while (remaining := deadline - clock()) > 0:
            sleep(remaining)
        started = clock()
        row["after_300ms"] = memory(package_processes(package))
        row["after_300ms_elapsed_ms"] = round((started - sent) * 1000, 3)
        row["after_300ms_sample_duration_ms"] = round((clock() - started) * 1000, 3)
        if hidden() or wait_for(hidden, max(0, sent + 1.5 - clock())):
            return
    # The HWND can disappear between the final poll and the ownership check.
    if hidden():
        return
    if win32process.GetWindowThreadProcessId(hwnd)[1] not in package_processes(package):
        raise RuntimeError("Refusing to close a non-test window")
    win32gui.PostMessage(hwnd, win32con.WM_CLOSE, 0, 0)
    row["close_method"] = "test-window-close"
    if not wait_for(hidden, 3):
        raise RuntimeError("Test viewer did not close")


def product_probe(root, package, report, release_guard, trials):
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

    def windows(fixture, owned):
        found = []
        def visit(hwnd, _):
            if win32gui.IsWindowVisible(hwnd) and win32process.GetWindowThreadProcessId(hwnd)[1] in owned:
                title = win32gui.GetWindowText(hwnd)
                if title not in report["observed_titles"]:
                    report["observed_titles"].append(title)
                if fixture.name.casefold() in title.casefold():
                    found.append(hwnd)
        win32gui.EnumWindows(visit, None)
        return found

    path = package / "FlashPeekHotkey.exe"
    with explorer(sources) as window:
        if not wait_for(lambda: win32gui.GetForegroundWindow() == window.HWND, 12):
            raise RuntimeError("Fixture Explorer window never became foreground")
        report["explorer"] = True
        tag = secrets.randbelow(0x3ffffffe) + 1
        env = dict(os.environ, FLASHPEEK_BENCH_KEY_TAG=f"{tag:x}",
                   FLASHPEEK_BENCH_EXPLORER_HWND=f"{window.HWND:x}")
        tray = subprocess.Popen([str(path)], cwd=package, env=env)
        try:
            def command(*args):
                return subprocess.run([str(path), *args], cwd=package, timeout=5).returncode
            if not wait_for(lambda: tray.poll() is None and command("--status") == 0):
                raise RuntimeError("Preview listener failed to report ready")
            time.sleep(1)
            report["idle"] = memory(package_processes(package))
            first = sources / "flashpeek-probe-0.png"
            select(window, first)
            # Shipping binary must ignore even the tag configured in its environment.
            # The isolated listener must ignore a different tag.
            send_space(window.HWND, tag if release_guard else tag + 1)
            if wait_for(lambda: windows(first, package_processes(package)), 2.5):
                raise RuntimeError("A Space event that must be ignored opened a preview")
            report["guard_verified"] = True
            if release_guard:
                return

            for i in range(trials):
                which = i % 2
                fixture = sources / f"flashpeek-probe-{which}.png"
                select(window, fixture)
                start = send_space(window.HWND, tag)
                report["space_sent"] += 1
                peak = {"private_bytes": 0, "working_set_bytes": 0}
                def content():
                    owned = package_processes(package)
                    for k, n in memory(owned).items():
                        if k in peak:
                            peak[k] = max(peak[k], n)
                    for hwnd in windows(fixture, owned):
                        image = match_screen(hwnd, COLORS[which])
                        if image:
                            return hwnd, image
                result = wait_for(content)
                if not result:
                    raise RuntimeError(f"Could not verify pixels after test Space {i+1}")
                ms = (time.perf_counter() - start) * 1000
                hwnd, image = result
                if i < 2:
                    image.save(root / f"frame-{i}.png")
                row = dict(fixture=fixture.name, pixels_verified_ms=round(ms, 1), sampled_peak=peak)
                report["trials"].append(row)
                close_viewer(hwnd, package, row)
                if not wait_for(lambda: win32gui.GetForegroundWindow() == window.HWND, 2):
                    win32gui.SetForegroundWindow(window.HWND)
        finally:
            if tray.poll() is None:
                try:
                    command("--stop")
                    tray.wait(timeout=5)
                finally:
                    if tray.poll() is None:
                        tray.terminate()
                        tray.wait(timeout=5)
            # Discard only residual processes from this disposable, exact
            # package path, after all timing and post-close samples are taken.
            if not wait_for(lambda: not package_processes(package), 4):
                residual = list(package_processes(package).values())
                report["cleanup_terminated_pids"] = [p.pid for p in residual]
                for proc in residual:
                    try:
                        proc.terminate()
                    except psutil.NoSuchProcess:
                        pass
                if psutil.wait_procs(residual, timeout=4)[1]:
                    raise RuntimeError("Test package left running processes")


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--root", required=True, type=Path)
    p.add_argument("--package", type=lambda s: Path(s).resolve())
    p.add_argument("--release-guard", action="store_true")
    p.add_argument("--trials", type=int, default=6, choices=range(2, 81, 2))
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
    report.update(explorer=False, space_sent=0, trials=[], observed_titles=[],
                  entry="shipping-negative" if a.release_guard else "test-only-explorer-space")
    try:
        if not eligible:
            raise RuntimeError("Input desktop is not usable")
        product_probe(a.root, a.package, report, a.release_guard, a.trials)
        report["status"] = "tested"
    except Exception as e:
        report.update(status="blocked", error=repr(e))
    finally:
        (a.root / "probe.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
        print(json.dumps(report))
    if report["status"] != "tested":
        raise SystemExit(1)


if __name__ == "__main__":
    main()
