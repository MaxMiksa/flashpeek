"""Measure PNG/PDF content paint and process-tree memory on a private Windows desktop."""
import argparse
from contextlib import redirect_stderr, redirect_stdout
import hashlib
import json
import os
from pathlib import Path
import platform
import random
import shutil
import subprocess
import sys
import tempfile
import time
import traceback

from PIL import Image, ImageDraw
import PIL
import psutil

from loading_desktop import on_private_desktop
from observations import (FIXTURES, RECOVERY_SECONDS, complete, observe_open, observe_recovery, request_job)
from run import HERE, POLL, FlashPeek, pipe, private_desktop, set_dpi, windows_info
from run_loading_eval import checked, jsonl


REPO = HERE.parents[1]
TIMEOUT = 5
HOLD_S = .25
SEED = 60317


def make_fixtures(root, smoke):
    root.mkdir()

    def chart(width, height, colors, transparent=False):
        image = Image.new("RGBA" if transparent else "RGB", (width, height))
        draw = ImageDraw.Draw(image)
        for i, color in enumerate(colors):
            x, y = i % 2 * (width // 2), i // 2 * (height // 2)
            draw.rectangle((x, y, x + width // 2 - 1, y + height // 2 - 1), fill=color)
        if transparent:
            draw.ellipse((0, 0, width // 5, height // 5), fill=(0, 0, 0, 0))
        return image

    size = (480, 360) if smoke else (4000, 3000)
    chart(*size, FIXTURES["paint.png"], transparent=True).save(root / "paint.png")
    colors = FIXTURES["paint.pdf"]
    size = (480, 360) if smoke else (1440, 1080)
    with chart(*size, colors) as first, chart(*size, colors[1:] + colors[:1]) as other:
        first.save(root / "paint.pdf", save_all=True, append_images=[other] * (1 if smoke else 23),
                   resolution=120, quality=92, creationDate=time.gmtime(0), modDate=time.gmtime(0))
    return {file.name: dict(bytes=file.stat().st_size, sha256=hashlib.sha256(file.read_bytes()).hexdigest())
            for file in sorted(root.iterdir())}  # Also warm the fixture file cache.


def run_cases(out, work, smoke, trials):
    bench = work / "bench"
    package = bench / "isolated" / "FlashPeek"
    root = bench / "fixtures"
    app_id = json.loads((package / "nsh/app.json").read_text(encoding="utf-8-sig"))["id"]
    config = json.loads((work / "build.json").read_text(encoding="utf-8"))
    if not set_dpi(-4):
        raise RuntimeError("Cannot set the observer's per-monitor DPI awareness")
    rng = random.Random(SEED)
    all_verified = True
    with (out / "observations.jsonl").open("x", encoding="utf-8") as data:
        jsonl(data, dict(type="run", schema=1, benchmark="preview-observations", smoke=smoke, trials=trials,
                         entry="benchmark-driver/normal-launcher", process_state="cold-no-listener", file_cache="warm",
                         window_observer="visible-nsh-hwnd", paint_observer="printwindow-client-fixture-colors",
                         memory_scope="job-descendants-excluding-driver", recovery_anchor="first-observed-window-hide",
                         checkpoints_s=RECOVERY_SECONDS, poll_ms=POLL * 1000, timeout_s=TIMEOUT, hold_s=HOLD_S,
                         seed=SEED, isolated_desktop=True, app_id=app_id, os=windows_info(),
                         cpu=os.environ.get("PROCESSOR_IDENTIFIER"), python=platform.python_version(),
                         pillow=PIL.__version__, psutil=psutil.__version__, **config))
        exe = package / "FlashPeek.exe"
        with private_desktop(package, app_id), pipe(bench / "FlashPeekBenchmark.exe", [exe, root, "--loading-eval"]) as proc:
            # Wait until the driver has initialized its own console, but do
            # not send any requests until it is in the job.
            app = FlashPeek(exe, proc, (), os.getpid())
            with request_job(proc.pid) as members:
                for trial in range(1, trials + 1):
                    order = list(FIXTURES)
                    rng.shuffle(order)
                    for name in order:
                        if members():
                            raise RuntimeError("Prior request still has live descendants; cannot start a cold trial")
                        file = root / name
                        row = observe_open(app, file, members, TIMEOUT)
                        if row["status"] in ("ready", "degraded"):
                            time.sleep(HOLD_S)
                            row.update(observe_recovery(app, members, TIMEOUT))
                        passed = complete(row)
                        all_verified &= passed
                        jsonl(data, dict(type="trial", fixture=name, trial=trial, verified=passed, **row))
                        if not passed:
                            print(f"Incomplete observation for trial {trial}, {name}; see observations.jsonl", flush=True)
                cleaned = app.reply(app.issue(action="audit-cleanup"))
                remaining = sorted(members())
                jsonl(data, dict(type="cleanup", remaining_pids=remaining, remaining_sessions=cleaned["remaining"],
                                 checked_sessions=cleaned["checkedRequests"]))
                if remaining or cleaned["remaining"] or cleaned["checkedRequests"] < trials * len(FIXTURES):
                    raise RuntimeError("Isolated cleanup was not verified; see observations.jsonl")
                proc.stdin.close()
                if proc.wait(5) != 0:
                    raise RuntimeError("Benchmark driver did not exit normally")
    return all_verified


def main(out, nsh, smoke, trials):
    out.mkdir(parents=True)  # Never overwrite another run.
    with tempfile.TemporaryDirectory(prefix="flashpeek-observe-") as scratch:
        work = Path(scratch)
        source = work / "source"
        # Build from a disposable mirror. Even generated NSH output stays out of app/.
        for name in ("app", "assets", "docs", "scripts", "updater", "windows"):
            shutil.copytree(REPO / name, source / name, ignore=shutil.ignore_patterns(".nsh", "__pycache__"))
        shutil.copyfile(REPO / "LICENSE", source / "LICENSE")
        ps = ["pwsh", "-NoProfile", "-File"]
        checked([*ps, source / "scripts/Build-Preview.ps1", "-NshExe", nsh,
                 "-OutputDir", work / "package"], out / "build.log")
        checked([*ps, HERE / "Prepare.ps1", "-Workspace", work / "bench", "-DriverOnly"], out / "prepare.log")
        checked([*ps, HERE / "Prepare-Isolated.ps1", "-Workspace", work / "bench", "-SourceDir", source,
                 "-PackageDir", work / "package/FlashPeek"], out / "isolation.log")
        head = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=REPO, text=True).strip()
        dirty = subprocess.check_output(["git", "status", "--porcelain", "--", "app", "assets", "updater", "windows"],
                                        cwd=REPO, text=True)
        config = dict(preview_commit=head, working_tree_build=bool(dirty), fixture_drive=work.drive,
                      nsh=subprocess.check_output([str(nsh), "--version"], text=True).strip(),
                      fixtures=make_fixtures(work / "bench/fixtures", smoke))
        (work / "build.json").write_text(json.dumps(config), encoding="utf-8")
        argv = [sys.executable, "-B", Path(__file__).resolve(), "--output-dir", out,
                "--worker", work, "--trials", str(trials)]
        override = os.environ.pop("FLASHPEEK_WARM_STANDBY_MS", None)
        try:
            code = on_private_desktop(argv + (["--smoke"] if smoke else []), REPO)
        finally:
            if override is not None:
                os.environ["FLASHPEEK_WARM_STANDBY_MS"] = override
    if code:
        raise SystemExit(f"Observation failed ({code}); see {out / 'benchmark.log'}")
    print(out / "observations.jsonl")


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--output-dir", type=lambda path: Path(path).resolve(), required=True)
    cli.add_argument("--nsh", type=Path, default=shutil.which("nsh"))
    cli.add_argument("--smoke", action="store_true", help="One round of lightweight PNG and two-page PDF")
    cli.add_argument("--trials", type=int, default=5, help="Rounds of both formats, except in smoke mode")
    cli.add_argument("--worker", type=Path, help=argparse.SUPPRESS)
    args = cli.parse_args()
    trials = 1 if args.smoke else args.trials
    if trials < 1:
        cli.error("--trials must be positive")
    if args.worker:
        with (args.output_dir / "benchmark.log").open("x", encoding="utf-8") as log, redirect_stdout(log), redirect_stderr(log):
            try:
                success = run_cases(args.output_dir, args.worker, args.smoke, trials)
            except Exception:
                traceback.print_exc()
                success = False
        sys.exit(0 if success else 1)
    if args.nsh is None:
        cli.error("Pass the path to NSH 0.7.2 via --nsh")
    main(args.output_dir, args.nsh.resolve(), args.smoke, trials)
