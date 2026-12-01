"""Measure PNG/PDF content paint and process-tree memory on a private Windows desktop."""
import argparse
from contextlib import redirect_stderr, redirect_stdout
import hashlib
import json
import os
from pathlib import Path
import platform
import random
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


def observe_trial(app, members, fixture, trial, data):
    if members():
        raise RuntimeError("Prior request still has live descendants; cannot start a cold trial")
    row = observe_open(app, fixture, members, TIMEOUT)
    if row["status"] in ("ready", "degraded"):
        time.sleep(HOLD_S)
        row.update(observe_recovery(app, members, TIMEOUT))
    passed = complete(row)
    jsonl(data, dict(type="trial", fixture=fixture.name, trial=trial, verified=passed, **row))
    if not passed:
        print(f"Incomplete observation for trial {trial}, {fixture.name}; see observations.jsonl", flush=True)

    # Reset only after the last recovery read (and after recording it). Use the
    # driver command directly: FlashPeek.reset() can terminate live processes.
    if members():
        raise RuntimeError("Request still has live descendants after observation; see observations.jsonl")
    if app.reply(app.issue(action="reset")).get("result") is not True:
        raise RuntimeError("Benchmark driver failed to clear its derivative cache")
    return passed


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
        jsonl(data, dict(type="run", schema=2, benchmark="preview-observations", smoke=smoke, trials=trials,
                         entry="benchmark-driver/normal-launcher", process_state="cold-no-listener", file_cache="warm",
                         derivative_cache="empty-per-trial",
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
                        all_verified &= observe_trial(app, members, root / name, trial, data)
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


def main(out, nsh, source, smoke, trials):
    head = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=source, text=True).strip()
    refs = out / "refs.json"
    if list(out.iterdir()) != [refs] or json.loads(refs.read_text(encoding="utf-8"))["candidate"] != head:
        raise RuntimeError("Expected a fresh report containing only refs.json for the candidate checkout")
    with tempfile.TemporaryDirectory(prefix="flashpeek-observe-") as scratch:
        work = Path(scratch)
        ps = ["pwsh", "-NoProfile", "-File"]
        checked([*ps, source / "scripts/Build-Preview.ps1", "-NshExe", nsh,
                 "-OutputDir", work / "package"], out / "build.log")
        checked([*ps, HERE / "Prepare.ps1", "-Workspace", work / "bench", "-SourceDir", source,
                 "-DriverOnly"], out / "prepare.log")
        checked([*ps, HERE / "Prepare-Isolated.ps1", "-Workspace", work / "bench", "-SourceDir", source,
                 "-PackageDir", work / "package/FlashPeek"], out / "isolation.log")
        config = dict(preview_commit=head, working_tree_build=False, fixture_drive=work.drive,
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
    cli.add_argument("--nsh", type=Path)
    cli.add_argument("--source-dir", type=Path, help="Disposable candidate worktree created by the workflow")
    cli.add_argument("--smoke", action="store_true", help="One round of lightweight PNG and two-page PDF")
    cli.add_argument("--trials", type=int, default=5, help="Rounds of both formats, except in smoke mode")
    cli.add_argument("--worker", type=Path, help=argparse.SUPPRESS)
    args = cli.parse_args()
    if not (os.getenv("GITHUB_ACTIONS") == "true" and os.getenv("GITHUB_EVENT_NAME") == "workflow_dispatch"
            and os.getenv("RUNNER_ENVIRONMENT") == "github-hosted"):
        cli.error("Use the observations suite in the manually dispatched FlashPeek Benchmark workflow")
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
    if args.nsh is None or args.source_dir is None:
        cli.error("Pass the pinned NSH SDK and the disposable candidate worktree")
    main(args.output_dir, args.nsh.resolve(), args.source_dir.resolve(), args.smoke, trials)
