"""Same-machine, same-fixture, same-methodology competitor benchmark (FlashPeek vs qlite / DirectLook / PowerToys Peek)."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import statistics
import struct
import subprocess
import sys
import time

import psutil

from desktop_e2e_native import make_solid_pdf, make_solid_png, qpc_now
from win_job_mem import tree_memory_bytes

MIB = 1 << 20

FULL_FIXTURES = [
    ("small.txt", "Text"),
    ("code.ts", "Code"),
    ("reading.md", "Markdown"),
    ("table.md", "Markdown"),
    ("log-8m.log", "Large text"),
    ("log-32m.log", "Large text"),
    ("small.png", "Image"),
    ("large.png", "Image"),
    ("large.jpg", "Image"),
    ("oversize.jpg", "Image"),
    ("orientation.jpg", "Image"),
    ("document.pdf", "PDF"),
    ("document.docx", "Office"),
    ("workbook.xlsx", "Office"),
    ("slides.pptx", "Office"),
    ("archive.zip", "Archive"),
    ("folder-overview", "Folder"),
    ("video-4k.mp4", "Media"),
    ("audio.wav", "Media"),
]


def _first_existing(paths: list[Path]) -> Path | None:
    for p in paths:
        if p.is_file():
            return p
    return None


def exe_group_memory_bytes(exe_names: tuple[str, ...]) -> dict[str, int]:
    """Sum private bytes and working set across all running processes matching any exe_names."""
    wanted = {n.lower() for n in exe_names}
    priv = 0
    ws = 0
    count = 0
    for p in psutil.process_iter(["name", "memory_info"]):
        try:
            name = (p.info.get("name") or "").lower()
            if name in wanted:
                mem = p.info.get("memory_info")
                if mem is not None:
                    priv += int(getattr(mem, "private", 0))
                    ws += int(getattr(mem, "wset", 0))
                    count += 1
        except (psutil.Error, AttributeError):
            continue
    return {"private_bytes": priv, "working_set_bytes": ws, "process_count": count}


def kill_exes(exe_names: tuple[str, ...]) -> None:
    wanted = {n.lower() for n in exe_names}
    for p in psutil.process_iter(["name"]):
        try:
            if (p.info.get("name") or "").lower() in wanted:
                p.kill()
        except psutil.Error:
            continue
    time.sleep(0.3)


def discover_competitors(args: argparse.Namespace) -> dict[str, dict[str, object]]:
    candidates: dict[str, dict[str, object]] = {
        "FlashPeek": {
            "exe": args.flashpeek,
            "exe_names": ("FlashPeek.exe", "FlashPeekWorker.exe"),
            "watch_exe": "FlashPeek.exe",
            "resident_args": ["--resident"],
            "use_direct_pipe": True,
            "cli_open": lambda exe, p: [str(exe), "--read-only", str(p)],
            "cli_close": lambda exe: [str(exe), "--close"],
        }
    }
    optional = {
        "qlite": (
            args.qlite or _first_existing([
                Path(r"D:\Apps\qlite\qlite-0.1.8\qlite.exe"),
                Path(r"D:\Apps\qlite\qlite.exe"),
                Path.home() / "AppData/Local/qlite/qlite.exe",
            ]),
            {
                "exe_names": ("qlite.exe",),
                "watch_exe": "qlite.exe",
                "resident_args": ["--helper"],
                "cli_open": lambda exe, p: [str(exe), str(p)],
            },
        ),
        "DirectLook": (
            args.directlook or _first_existing([
                Path(r"D:\Apps\RustyFiles\current\directlook.exe"),
            ]),
            {
                "exe_names": ("directlook.exe",),
                "watch_exe": "directlook.exe",
                "resident_args": None,
                "cli_open": lambda exe, p: [str(exe), str(p)],
            },
        ),
        "PowerToysPeek": (
            args.powertoys_peek or _first_existing([
                Path(r"C:\Program Files\PowerToys\WinUI3Apps\PowerToys.Peek.UI.exe"),
                Path.home() / "AppData/Local/PowerToys/WinUI3Apps/PowerToys.Peek.UI.exe",
            ]),
            {
                "exe_names": ("PowerToys.Peek.UI.exe",),
                "watch_exe": "PowerToys.Peek.UI.exe",
                "resident_args": [],
                "cli_open": lambda exe, p: [str(exe), str(p)],
            },
        ),
    }
    for name, (exe_path, meta) in optional.items():
        if exe_path and Path(exe_path).is_file():
            candidates[name] = {"exe": Path(exe_path), **meta}
    return candidates


def find_flashpeek_pipe() -> str | None:
    import win32file
    try:
        matches = win32file.FindFilesW(r"\\.\pipe\FlashPeek.Native.v1.*")
        if matches:
            return r"\\.\pipe\\" + matches[0][8]
    except Exception:
        pass
    return None


def send_flashpeek_pipe(pipe_name: str, path_str: str, flags: int) -> None:
    import win32file
    encoded = path_str.encode("utf-16-le") if path_str else b""
    units = len(encoded) // 2
    header = struct.pack("<IIIIQ", 0x31515046, units, flags, 0, 0)
    h = win32file.CreateFile(
        pipe_name,
        win32file.GENERIC_READ | win32file.GENERIC_WRITE,
        0,
        None,
        win32file.OPEN_EXISTING,
        0,
        None,
    )
    try:
        win32file.WriteFile(h, header + encoded)
        win32file.ReadFile(h, 4096)
    finally:
        win32file.CloseHandle(h)


def measure_fixture_exe(
    spec: dict[str, object],
    capture_exe: Path,
    fixture_path: Path,
    trials: int,
) -> list[dict[str, object]]:
    exe: Path = spec["exe"]  # type: ignore[assignment]
    watch_exe: str = str(spec["watch_exe"])
    exe_names: tuple[str, ...] = spec["exe_names"]  # type: ignore[assignment]
    rows: list[dict[str, object]] = []

    for _ in range(trials):
        watcher = subprocess.Popen(
            [str(capture_exe), "--watch-exe", watch_exe, "8000"],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
        )
        watcher.stdout.readline()  # READY
        pipe_name = find_flashpeek_pipe() if spec.get("use_direct_pipe") else None
        trig = qpc_now()
        cli_proc = None
        if pipe_name:
            send_flashpeek_pipe(pipe_name, str(fixture_path), 4)  # readOnlyFlag=4
        else:
            cli_proc = subprocess.Popen(
                spec["cli_open"](exe, fixture_path),  # type: ignore[operator]
                cwd=exe.parent,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
            )
        out, _ = watcher.communicate(timeout=12)
        open_mem = exe_group_memory_bytes(exe_names)

        if pipe_name:
            send_flashpeek_pipe(pipe_name, "", 8)  # closeFlag=8
        elif "cli_close" in spec:
            subprocess.run(
                spec["cli_close"](exe),  # type: ignore[operator]
                cwd=exe.parent,
                capture_output=True,
                timeout=10,
                creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
            )
        elif spec.get("resident_args") is None and cli_proc is not None:
            cli_proc.terminate()
        else:
            if cli_proc is not None and cli_proc.poll() is None:
                cli_proc.terminate()
            else:
                import win32api, win32con
                win32api.keybd_event(win32con.VK_ESCAPE, 0, 0, 0)
                win32api.keybd_event(win32con.VK_ESCAPE, 0, win32con.KEYEVENTF_KEYUP, 0)
        if cli_proc is not None:
            try:
                cli_proc.wait(timeout=2)
            except subprocess.TimeoutExpired:
                cli_proc.kill()
        time.sleep(0.2)

        try:
            row = json.loads(out.strip().splitlines()[-1])
            if row.get("qpcFreqHz"):
                freq = float(row["qpcFreqHz"])

                def elapsed_ms(field: str) -> float | None:
                    stamp = row.get(field)
                    if stamp is None or int(stamp) < trig:
                        return None
                    return round((int(stamp) - trig) * 1000.0 / freq, 2)

                row["visibleMs"] = elapsed_ms("visibleQpc")
                row["firstPresentMs"] = elapsed_ms("firstPresentQpc")
                row["contentPresentMs"] = elapsed_ms("contentPresentQpc")
                # Prefer observed non-blank content; fall back for uniform content
                # and older capture binaries that did not report this timestamp.
                row["firstMeaningfulMs"] = next(
                    (ms for ms in (
                        elapsed_ms("firstNonBlankPresentQpc"), row["contentPresentMs"], row["firstPresentMs"]
                    ) if ms is not None),
                    None,
                )
            row["open_tree_private_mib"] = round(open_mem["private_bytes"] / MIB, 2)
        except Exception:
            row = {"status": "parse-error"}
        rows.append(row)
    return rows


def measure_app(
    name: str,
    spec: dict[str, object],
    capture_exe: Path,
    fixtures: list[tuple[str, Path]],
    trials: int,
) -> dict[str, object]:
    exe: Path = spec["exe"]  # type: ignore[assignment]
    exe_names: tuple[str, ...] = spec["exe_names"]  # type: ignore[assignment]
    if not exe.is_file():
        return {"status": "missing"}

    kill_exes(exe_names)
    proc = None
    if spec.get("resident_args") is not None:
        proc = subprocess.Popen(
            [str(exe), *spec["resident_args"]],  # type: ignore[misc]
            cwd=exe.parent,
            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
        )
    try:
        if proc is not None:
            time.sleep(2.5)
            if proc.poll() is not None:
                return {"status": f"exited({proc.returncode})"}
            idle_mem = exe_group_memory_bytes(exe_names)
        else:
            idle_mem = {"private_bytes": 0, "working_set_bytes": 0}

        per_fixture: dict[str, list[dict[str, object]]] = {}
        for fname, fpath in fixtures:
            per_fixture[fname] = measure_fixture_exe(spec, capture_exe, fpath, trials)

        if proc is not None:
            time.sleep(2.5)
            post_mem = exe_group_memory_bytes(exe_names)
        else:
            post_mem = {"private_bytes": 0, "working_set_bytes": 0}

        return {
            "status": "ok",
            "exe": str(exe),
            "idle_tree_private_mib": round(idle_mem["private_bytes"] / MIB, 2),
            "idle_tree_ws_mib": round(idle_mem["working_set_bytes"] / MIB, 2),
            "post_close_tree_private_mib": round(post_mem["private_bytes"] / MIB, 2),
            "fixtures": per_fixture,
        }
    finally:
        kill_exes(exe_names)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--flashpeek", type=lambda s: Path(s).resolve(), default=Path("dist/native/FlashPeek.exe").resolve())
    parser.add_argument("--capture", type=lambda s: Path(s).resolve(), default=Path("dist/native-bench/BenchCapture.exe").resolve())
    parser.add_argument("--qlite", type=lambda s: Path(s).resolve())
    parser.add_argument("--directlook", type=lambda s: Path(s).resolve())
    parser.add_argument("--powertoys-peek", type=lambda s: Path(s).resolve())
    parser.add_argument("--full", action="store_true", help="Run all 19 normal fixtures instead of 2 solid-color probes")
    parser.add_argument("--flashpeek-only", action="store_true", help="Only measure FlashPeek (compare against fixed baseline)")
    parser.add_argument("--trials", type=int, default=3)
    parser.add_argument("--output", type=lambda s: Path(s).resolve(), required=True)
    args = parser.parse_args()

    args.output.mkdir(parents=True, exist_ok=True)
    work_dir = args.output / "fixtures"
    work_dir.mkdir(parents=True, exist_ok=True)

    if args.full:
        from fixtures import generate
        generate(work_dir, "ffmpeg")
        fixtures = [(name, work_dir / name) for name, _ in FULL_FIXTURES]
    else:
        p_png = work_dir / "paint.png"
        p_pdf = work_dir / "paint.pdf"
        make_solid_png(p_png, (214, 46, 106))
        make_solid_pdf(p_pdf, (27, 124, 197))
        fixtures = [("paint.png", p_png), ("paint.pdf", p_pdf)]

    apps = discover_competitors(args)
    if args.flashpeek_only:
        apps = {"FlashPeek": apps["FlashPeek"]}
    if args.full and "PowerToysPeek" in apps:
        # PowerToys.Peek.UI.exe cannot be opened directly via CLI arg; measure idle only or skip full loop.
        pass

    report_data: dict[str, dict[str, object]] = {}
    for name, spec in apps.items():
        if name == "PowerToysPeek" and args.full:
            # Quick idle-only probe for PowerToysPeek in full mode.
            report_data[name] = measure_app(name, spec, args.capture, [], 1)
        else:
            report_data[name] = measure_app(name, spec, args.capture, fixtures, args.trials)

    lines = [
        "# Same-Machine Competitor Benchmark (DXGI Settled Present + Process Tree Memory)",
        "",
        "## 1. Idle & Post-Close Memory",
        "",
        "| App | Status | Idle Tree Private / WS (MiB) | Post-close Tree Private (MiB) |",
        "| --- | --- | ---: | ---: |",
    ]
    for name, res in report_data.items():
        if res.get("status") != "ok":
            lines.append(f"| {name} | {res.get('status')} | — | — |")
        else:
            lines.append(
                f"| {name} | ok | {res['idle_tree_private_mib']:.2f} / {res['idle_tree_ws_mib']:.2f} | "
                f"{res['post_close_tree_private_mib']:.2f} |"
            )

    active_apps = [n for n, r in report_data.items() if r.get("status") == "ok" and r.get("fixtures")]
    if active_apps:
        lines.extend([
            "",
            "## 2. Per-Fixture DXGI Content-Settled Present p50 (ms) & Open Tree Private (MiB)",
            "",
            "| Fixture | " + " | ".join(f"{a} Present / Mem" for a in active_apps) + " |",
            "| --- | " + " | ".join("---:" for _ in active_apps) + " |",
        ])
        for fname, _fpath in fixtures:
            cells = []
            for a in active_apps:
                rows = report_data[a]["fixtures"].get(fname, [])  # type: ignore[union-attr]
                ok_rows = [r for r in rows if r.get("status") == "ok" and r.get("contentPresentMs") is not None]
                if not ok_rows:
                    cells.append("—")
                else:
                    p50 = statistics.median([float(r["contentPresentMs"]) for r in ok_rows])
                    mem = statistics.median([float(r["open_tree_private_mib"]) for r in ok_rows])
                    cells.append(f"{p50:.1f} ms / {mem:.1f} MiB")
            lines.append(f"| `{fname}` | " + " | ".join(cells) + " |")

    (args.output / "competitor_results.json").write_text(json.dumps(report_data, indent=2), encoding="utf-8")
    (args.output / "competitor_report.md").write_text("\n".join(lines) + "\n", encoding="utf-8")
    print("\n".join(lines))
    return 0


if __name__ == "__main__":
    sys.exit(main())
