"""Real independent windows on an occupied desktop; not a normal standby benchmark."""
import argparse
from contextlib import ExitStack
import json
from pathlib import Path
import random
import time

from run import HERE, Metadata, FlashPeek, measure, pipe, processes, set_dpi


def run(args):
    set_dpi(-4)
    exe = args.preview.resolve()
    fixtures = args.workspace.resolve() / "fixtures"
    files = [fixtures / s for s in args.files]
    for path in files:
        path.read_bytes()
    rng = random.Random(60317)
    with args.output.open("x", encoding="utf-8") as out, ExitStack() as resources:
        def emit(line):
            out.write(json.dumps(line) + "\n")
            out.flush()
        initial = list(processes())
        meta = Metadata(resources.enter_context(pipe("pwsh", ["-NoProfile", "-File", HERE / "Observe-ProcessTitle.ps1"])))
        driver = resources.enter_context(pipe(args.driver or args.workspace.resolve() / "FlashPeekBenchmark.exe", [exe, fixtures, "--comparison"]))
        app = FlashPeek(exe, driver, initial, meta.proc.pid)
        emit(dict(type="run", lane_kind="comparison", label=args.label, time=time.strftime("%FT%T%z"),
                  trials=args.trials, preview=str(exe), file_bytes={f.name:f.stat().st_size for f in files}))
        try:
            for i in range(args.trials):
                order = files.copy()
                rng.shuffle(order)
                for path in order:
                    row = measure(app, meta, path, args, "comparison", i+1, None)
                    emit(dict(row, build=args.label))
                    app.reset()
        finally:
            app.reset()
            live, _ = app.discover()
            emit(dict(type="cleanup", preview_processes_left=[p.pid for p, _ in live], forced_terminations=app.forced))
            if live:
                raise RuntimeError("Comparison runner still active")


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    for name in ("preview", "workspace", "output"):
        p.add_argument("--"+name, type=Path, required=True)
    p.add_argument("--files", nargs="+", default=["small.txt", "log-32m.log", "video-4k.mp4"])
    p.add_argument("--label", required=True)
    p.add_argument("--driver", type=lambda s:Path(s).resolve())
    p.add_argument("--trials", type=int, default=5)
    p.add_argument("--timeout", type=float, default=4.5)
    p.add_argument("--hold", type=float, default=.85)
    p.add_argument("--pixels", action=argparse.BooleanOptionalAction, default=True)
    run(p.parse_args())
