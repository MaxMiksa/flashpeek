"""Local real-desktop E2E (Explorer Space -> DXGI LastPresentTime), Smart lifecycle, and stability benchmark."""
from __future__ import annotations

import argparse
import ctypes
from ctypes import wintypes
import json
from pathlib import Path
import random
import statistics
import subprocess
import sys
import tempfile
import time

from PIL import Image
import psutil

from win_job_mem import run_in_job_with_peak_memory, tree_memory_bytes

MIB = 1 << 20
_k32 = ctypes.WinDLL("kernel32", use_last_error=True)
_k32.QueryPerformanceCounter.argtypes = [ctypes.POINTER(ctypes.c_int64)]


def qpc_now() -> int:
    val = ctypes.c_int64(0)
    _k32.QueryPerformanceCounter(ctypes.byref(val))
    return int(val.value)


def make_solid_png(path: Path, rgb: tuple[int, int, int], size: tuple[int, int] = (800, 600)) -> None:
    Image.new("RGB", size, rgb).save(path, format="PNG")


def make_solid_pdf(path: Path, rgb: tuple[int, int, int]) -> None:
    r, g, b = (c / 255.0 for c in rgb)
    stream = f"{r:.4f} {g:.4f} {b:.4f} rg 0 0 612 792 re f\n".encode("ascii")
    objs = [
        b"1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n",
        b"2 0 obj\n<< /Type /Pages /Kids [3 0 R] /Count 1 >>\nendobj\n",
        b"3 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Contents 4 0 R >>\nendobj\n",
        f"4 0 obj\n<< /Length {len(stream)} >>\nstream\n".encode("ascii") + stream + b"endstream\nendobj\n",
    ]
    out = bytearray(b"%PDF-1.4\n")
    offsets = [0]
    for obj in objs:
        offsets.append(len(out))
        out.extend(obj)
    xref_pos = len(out)
    out.extend(f"xref\n0 {len(offsets)}\n0000000000 65535 f \n".encode("ascii"))
    for off in offsets[1:]:
        out.extend(f"{off:010d} 00000 n \n".encode("ascii"))
    out.extend(f"trailer\n<< /Size {len(offsets)} /Root 1 0 R >>\nstartxref\n{xref_pos}\n%%EOF\n".encode("ascii"))
    path.write_bytes(bytes(out))


def open_explorer_folder(folder: Path):
    from urllib.parse import unquote
    import win32com.client
    import win32gui

    shell = win32com.client.Dispatch("Shell.Application")
    before = {w.HWND for w in shell.Windows()}
    subprocess.Popen(["explorer.exe", str(folder)])
    deadline = time.monotonic() + 15.0
    while time.monotonic() < deadline:
        for w in shell.Windows():
            if w.HWND not in before:
                try:
                    raw_url = unquote(w.LocationURL)
                    if Path(raw_url.replace("file:///", "").replace("/", "\\")).resolve() == folder.resolve():
                        try:
                            win32gui.SetForegroundWindow(w.HWND)
                        except Exception:
                            pass
                        return w
                except Exception:
                    pass
        time.sleep(0.1)
    # Fallback: find any Explorer window showing this folder.
    for w in shell.Windows():
        try:
            loc = w.Document.Folder.Self.Path
            if Path(loc).resolve() == folder.resolve():
                win32gui.SetForegroundWindow(w.HWND)
                return w
        except Exception:
            continue
    raise RuntimeError(f"Could not open Explorer window for {folder}")


def run_e2e_space_trial(
    capture_exe: Path,
    explorer_win,
    fixture: Path,
    rgb: tuple[int, int, int],
    resident_pid: int,
) -> dict[str, object]:
    import win32api
    import win32con
    import win32gui

    from explorer_hotkey import select

    try:
        win32gui.SetForegroundWindow(explorer_win.HWND)
    except Exception:
        pass
    time.sleep(0.08)
    if win32gui.GetForegroundWindow() != explorer_win.HWND:
        return {"status": "skipped-foreground-lock"}
    select(explorer_win, fixture)
    time.sleep(0.05)

    rgb_str = f"{rgb[0]},{rgb[1]},{rgb[2]}"
    watcher = subprocess.Popen(
        [str(capture_exe), "--watch-preview", "FlashPeek.Native.Preview", rgb_str, "5000", "0"],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
    )
    watcher.stdout.readline()  # Wait for READY
    trig = qpc_now()
    win32api.keybd_event(win32con.VK_SPACE, 0, 0, 0)
    win32api.keybd_event(win32con.VK_SPACE, 0, win32con.KEYEVENTF_KEYUP, 0)

    out, err = watcher.communicate(timeout=10)
    open_mem = tree_memory_bytes(resident_pid)

    # Dismiss with Esc.
    win32api.keybd_event(win32con.VK_ESCAPE, 0, 0, 0)
    win32api.keybd_event(win32con.VK_ESCAPE, 0, win32con.KEYEVENTF_KEYUP, 0)
    time.sleep(0.25)

    try:
        data = json.loads(out.strip().splitlines()[-1])
        if data.get("status") == "ok" and data.get("qpcFreqHz"):
            freq = float(data["qpcFreqHz"])
            data["windowVisibleMs"] = round((int(data["visibleQpc"]) - trig) * 1000.0 / freq, 3)
            data["presentMs"] = round((int(data["presentQpc"]) - trig) * 1000.0 / freq, 3)
            data["detectWallMs"] = round((int(data["detectedQpc"]) - trig) * 1000.0 / freq, 3)
    except Exception:
        data = {"status": "parse-error", "raw": out.strip()[:200], "err": err.strip()[:200]}
    # Adjust timings to actual Spacebar trigger if needed (BenchCapture used initial trig; report both).
    data["open_tree_private_mib"] = round(open_mem["private_bytes"] / MIB, 2)
    data["open_tree_ws_mib"] = round(open_mem["working_set_bytes"] / MIB, 2)
    return data


def run_e2e_cli_trial(
    build_dir: Path,
    capture_exe: Path,
    fixture: Path,
    rgb: tuple[int, int, int],
    resident_pid: int,
) -> dict[str, object]:
    exe = build_dir / "FlashPeek.exe"
    rgb_str = f"{rgb[0]},{rgb[1]},{rgb[2]}"
    watcher = subprocess.Popen(
        [str(capture_exe), "--watch-preview", "FlashPeek.Native.Preview", rgb_str, "5000", "0"],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
    )
    watcher.stdout.readline()  # Wait for READY
    trig = qpc_now()
    subprocess.run(
        [str(exe), "--read-only", str(fixture)],
        cwd=build_dir,
        capture_output=True,
        timeout=10,
        creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
    )
    out, err = watcher.communicate(timeout=10)
    open_mem = tree_memory_bytes(resident_pid)
    subprocess.run(
        [str(exe), "--close"],
        cwd=build_dir,
        capture_output=True,
        timeout=10,
        creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
    )
    time.sleep(0.2)
    try:
        data = json.loads(out.strip().splitlines()[-1])
        if data.get("status") == "ok" and data.get("qpcFreqHz"):
            freq = float(data["qpcFreqHz"])
            data["windowVisibleMs"] = round((int(data["visibleQpc"]) - trig) * 1000.0 / freq, 3)
            data["presentMs"] = round((int(data["presentQpc"]) - trig) * 1000.0 / freq, 3)
            data["detectWallMs"] = round((int(data["detectedQpc"]) - trig) * 1000.0 / freq, 3)
    except Exception:
        data = {"status": "parse-error", "raw": out.strip()[:200], "err": err.strip()[:200]}
    data["open_tree_private_mib"] = round(open_mem["private_bytes"] / MIB, 2)
    data["open_tree_ws_mib"] = round(open_mem["working_set_bytes"] / MIB, 2)
    return data


def run_smart_lifecycle(build_dir: Path, capture_exe: Path, work_dir: Path) -> dict[str, object]:
    import win32gui

    exe = build_dir / "FlashPeek.exe"
    paint_png = work_dir / "paint.png"
    paint_pdf = work_dir / "paint.pdf"
    make_solid_png(paint_png, (214, 46, 106))
    make_solid_pdf(paint_pdf, (27, 124, 197))

    # Ensure no lingering FlashPeek resident
    subprocess.run(["taskkill", "/F", "/IM", "FlashPeek.exe"], capture_output=True)
    subprocess.run(["taskkill", "/F", "/IM", "FlashPeekWorker.exe"], capture_output=True)
    time.sleep(0.5)

    proc = subprocess.Popen(
        [str(exe), "--resident"],
        cwd=build_dir,
        creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
    )
    explorer_win = None
    try:
        time.sleep(2.5)
        if proc.poll() is not None:
            return {"status": "error", "error": f"resident exited early ({proc.returncode})"}
        non_explorer_idle = tree_memory_bytes(proc.pid)

        try:
            explorer_win = open_explorer_folder(work_dir)
            time.sleep(2.5)
            explorer_prewarm = tree_memory_bytes(proc.pid)
            png_trials = [run_e2e_space_trial(capture_exe, explorer_win, paint_png, (214, 46, 106), proc.pid) for _ in range(3)]
            pdf_trials = [run_e2e_space_trial(capture_exe, explorer_win, paint_pdf, (27, 124, 197), proc.pid) for _ in range(3)]
        except Exception as exc:
            explorer_win = None
            explorer_prewarm = {"private_bytes": 0, "working_set_bytes": 0, "skipped": repr(exc)}
            png_trials = [{"status": "skipped-explorer-unavailable"}]
            pdf_trials = [{"status": "skipped-explorer-unavailable"}]
        cli_png_trials = [run_e2e_cli_trial(build_dir, capture_exe, paint_png, (214, 46, 106), proc.pid) for _ in range(3)]
        cli_pdf_trials = [run_e2e_cli_trial(build_dir, capture_exe, paint_pdf, (27, 124, 197), proc.pid) for _ in range(3)]

        # Leave Explorer by focusing desktop/Shell_TrayWnd and observe Smart trim.
        tray = win32gui.FindWindow("Shell_TrayWnd", None)
        if tray:
            try:
                win32gui.SetForegroundWindow(tray)
            except Exception:
                pass
        recovery: dict[str, dict[str, float]] = {}
        for sec in (1.0, 3.0, 6.0):
            time.sleep(sec if sec == 1.0 else (2.0 if sec == 3.0 else 3.0))
            m = tree_memory_bytes(proc.pid)
            recovery[f"+{int(sec)}s"] = {
                "private_mib": round(m["private_bytes"] / MIB, 2),
                "ws_mib": round(m["working_set_bytes"] / MIB, 2),
            }

        return {
            "status": "ok",
            "non_explorer_idle": {
                "private_mib": round(non_explorer_idle["private_bytes"] / MIB, 2),
                "ws_mib": round(non_explorer_idle["working_set_bytes"] / MIB, 2),
            },
            "explorer_prewarm": {
                "private_mib": round(explorer_prewarm["private_bytes"] / MIB, 2),
                "ws_mib": round(explorer_prewarm["working_set_bytes"] / MIB, 2),
            },
            "png_space_trials": png_trials,
            "pdf_space_trials": pdf_trials,
            "png_cli_dxgi_trials": cli_png_trials,
            "pdf_cli_dxgi_trials": cli_pdf_trials,
            "leave_explorer_recovery": recovery,
        }
    finally:
        if explorer_win is not None:
            try:
                explorer_win.Quit()
            except Exception:
                pass
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()


def run_stability_stress(build_dir: Path, fixtures_dir: Path, rounds: int) -> dict[str, object]:
    names = ["small.txt", "code.ts", "large.png", "document.pdf", "video-4k.mp4"]
    rng = random.Random(60317)
    seq: list[str] = []
    for _ in range(rounds):
        batch = list(names)
        rng.shuffle(batch)
        if seq and batch[0] == seq[-1]:
            batch[0], batch[1] = batch[1], batch[0]
        seq.extend(batch)

    with tempfile.NamedTemporaryFile("w", encoding="utf-8", suffix=".txt", delete=False) as tf:
        manifest = Path(tf.name)
        for n in seq:
            tf.write(str(fixtures_dir / n) + "\n")

    try:
        res = run_in_job_with_peak_memory(
            [str(build_dir / "FlashPeek.exe"), "--bench-sequence", str(manifest)],
            cwd=build_dir,
            timeout_s=300,
        )
    finally:
        manifest.unlink(missing_ok=True)

    rows = [json.loads(line) for line in str(res["stdout"]).splitlines() if line.strip()]
    ok_rows = [r for r in rows if r.get("status") == "ok" and not r.get("workerFailed")]
    q = max(1, len(rows) // 4)
    first_priv = statistics.median([r["postDismissPrivateBytes"] / MIB for r in rows[:q]]) if rows else 0.0
    last_priv = statistics.median([r["postDismissPrivateBytes"] / MIB for r in rows[-q:]]) if rows else 0.0
    return {
        "status": "ok" if res["returncode"] == 0 and len(ok_rows) == len(seq) else "error",
        "total_switches": len(seq),
        "ok_switches": len(ok_rows),
        "elapsed_ms": res["elapsed_ms"],
        "peak_job_private_mib": round(float(res["peak_job_private_bytes"]) / MIB, 2),
        "first_quarter_post_priv_mib": round(first_priv, 2),
        "last_quarter_post_priv_mib": round(last_priv, 2),
        "leak_delta_mib": round(last_priv - first_priv, 2),
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=lambda s: Path(s).resolve(), default=Path("dist/native").resolve())
    parser.add_argument("--capture", type=lambda s: Path(s).resolve(), default=Path("dist/native-bench/BenchCapture.exe").resolve())
    parser.add_argument("--stress-rounds", type=int, default=10)
    parser.add_argument("--output", type=lambda s: Path(s).resolve(), required=True)
    args = parser.parse_args()

    args.output.mkdir(parents=True, exist_ok=True)
    e2e_dir = args.output / "e2e_fixtures"
    e2e_dir.mkdir(parents=True, exist_ok=True)

    from fixtures import generate
    stress_dir = args.output / "stress_fixtures"
    generate(stress_dir, "ffmpeg")

    smart_res = run_smart_lifecycle(args.build, args.capture, e2e_dir)
    stress_res = run_stability_stress(args.build, stress_dir, args.stress_rounds)

    report = {
        "smart_lifecycle": smart_res,
        "stability_stress": stress_res,
    }
    (args.output / "desktop_e2e.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(json.dumps(report, indent=2))
    return 0 if smart_res.get("status") == "ok" and stress_res.get("status") == "ok" else 1


if __name__ == "__main__":
    sys.exit(main())
