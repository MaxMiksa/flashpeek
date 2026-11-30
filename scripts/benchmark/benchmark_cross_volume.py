r"""Compare real media workers, not Explorer/Viewer or playback. Windows only.

Run in PowerShell (replace the revision if comparing a different baseline):
  python scripts/benchmark/benchmark_cross_volume.py --source-dir D:\tmp --target-dir $env:TEMP --baseline-ref 80e9c0c --output "$env:TEMP\media-runs.jsonl" --rounds 24
Alternatively pass repeated --worker LABEL=EXE for already built variants;
these give worker_ms only unless built with the timing wrapper below.
"""
import argparse
import contextlib
import datetime as dt
import itertools
import json
import os
from pathlib import Path
import platform
import random
import shutil
import statistics
import struct
import subprocess
import tempfile
import time


SIZE = 64 << 20
SEED = 20261130


def build_pair(directory, revision):
    """Only stagePlayback's translation unit differs; never modify the repo/build dist."""
    repo = Path(__file__).resolve().parents[2]
    ref = subprocess.check_output(["git", "rev-parse", "--verify", "--end-of-options",
                                   revision + "^{commit}"], cwd=repo, text=True).strip()
    baseline = subprocess.check_output(["git", "show", ref + ":windows/media/MediaProtection.cpp"], cwd=repo)
    for name in ("scripts/Build-PreviewMedia.ps1", "scripts/PreviewNativeBuild.ps1",
                 "assets/icons/preview.ico", "windows/PreviewIcon.h", "windows/PreviewIcon.rc"):
        (directory / name).parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(repo / name, directory / name)
    media = directory / "windows/media"
    shutil.copytree(repo / "windows/media", media)
    unit = media / "MediaProtection.cpp"
    release = unit.read_bytes()
    unit.write_text(r'''#include <cstdio>
#define stagePlayback unmeasuredStagePlayback
#include "stage-implementation.inl"
#undef stagePlayback
namespace preview_media {
void stagePlayback(const wchar_t* source, const wchar_t* output) {
    LARGE_INTEGER begin, end, frequency;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&begin);
    unmeasuredStagePlayback(source, output);
    QueryPerformanceCounter(&end);
    std::fprintf(stderr, "stage_ms=%.6f\n", (end.QuadPart - begin.QuadPart) * 1000. / frequency.QuadPart);
}
}
''', encoding="utf-8")
    workers = {}
    for label, impl in ((f"baseline-{ref[:8]}", baseline), ("production", release)):
        (media / "stage-implementation.inl").write_bytes(impl)
        exe = directory / label / "FlashPeekMedia.exe"
        exe.parent.mkdir()
        subprocess.run(["pwsh", "-NoProfile", "-File", directory / "scripts/Build-PreviewMedia.ps1",
                        "-OutputFile", exe], creationflags=subprocess.CREATE_NO_WINDOW, check=True)
        workers[label] = exe
    return workers


def fixture(path):
    rng = random.Random(SEED)
    with path.open("xb") as f:
        f.write(struct.pack("<4sI4s4sIHHIIHH4sI", b"RIFF", SIZE - 8, b"WAVE",
                            b"fmt ", 16, 1, 2, 48000, 192000, 4, 16, b"data", SIZE - 44))
        for offset in range(44, SIZE, 1 << 20):
            f.write(rng.randbytes(min(1 << 20, SIZE - offset)))


def identical(a, b):
    with a.open("rb") as x, b.open("rb") as y:
        return all(i == j for i, j in itertools.zip_longest(
            iter(lambda: x.read(1 << 20), b""), iter(lambda: y.read(1 << 20), b"")))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source-dir", type=Path, required=True)
    parser.add_argument("--target-dir", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--worker", action="append", metavar="LABEL=EXE", default=[])
    mode.add_argument("--baseline-ref", help="build and time the baseline and working tree in TEMP")
    parser.add_argument("--rounds", type=int, default=12)
    args = parser.parse_args()
    workers = {label: Path(path).resolve(strict=True)
               for label, path in (w.split("=", 1) for w in args.worker)}
    if len(workers) != len(args.worker) or args.rounds < 1 or os.name != "nt":
        parser.error("Windows, unique worker labels and at least one measured round required")
    source_dir, target_dir = (p.resolve(strict=True) for p in (args.source_dir, args.target_dir))
    if source_dir.stat().st_dev == target_dir.stat().st_dev:
        parser.error("source and target must be distinct volumes")
    rng = random.Random(SEED)
    with contextlib.ExitStack() as stack:
        if args.baseline_ref:
            build = Path(stack.enter_context(tempfile.TemporaryDirectory(prefix="preview-media-build-")))
            workers = build_pair(build, args.baseline_ref)
        samples = {label: [] for label in workers}
        source = Path(stack.enter_context(tempfile.TemporaryDirectory(dir=source_dir))) / "pcm.wav"
        target = Path(stack.enter_context(tempfile.TemporaryDirectory(dir=target_dir)))
        log = stack.enter_context(args.output.open("x", encoding="utf-8"))
        fixture(source)
        labels = list(workers)
        for r in range(args.rounds + 1):
            # One warmup per binary. Rotate a random ordering each block to
            # balance the position within each measured round.
            if r <= 1 or (r - 1) % len(labels) == 0:
                rng.shuffle(labels)
            shift = max(0, r - 1) % len(labels)
            for position, label in enumerate(labels[shift:] + labels[:shift]):
                output, poster = target / "media.wav", target / "poster.tmp"
                t0 = time.perf_counter_ns()
                result = subprocess.run([workers[label], "probe-or-poster", source, poster,
                                         "--ext", "wav", "--stage", output], capture_output=True,
                                        creationflags=subprocess.CREATE_NO_WINDOW, timeout=10)
                worker_ms = (time.perf_counter_ns() - t0) / 1e6
                result.check_returncode()
                reply = json.loads(result.stdout)
                if (reply.get("playable") is not True or reply.get("durationMs") !=
                        (SIZE - 44) * 1000 // 192000 or poster.exists() or not identical(source, output)):
                    raise RuntimeError(f"{label}: staged bytes or probe result invalid")
                output.unlink()
                # Optional build-only instrumentation around stagePlayback.
                stage = [float(s.removeprefix("stage_ms=")) for s in
                         result.stderr.decode("ascii").splitlines() if s.startswith("stage_ms=")]
                row = dict(scenario="cross-volume-pcm-stage", variant=label, round=r,
                           warmup=r == 0, order=position, bytes=SIZE, worker_ms=worker_ms,
                           stage_ms=stage[0] if len(stage) == 1 else None,
                           source_volume=source_dir.drive, target_volume=target_dir.drive,
                           source_dev=source.stat().st_dev, target_dev=target.stat().st_dev,
                           windows=platform.version(), utc=dt.datetime.now(dt.timezone.utc).isoformat(),
                           fixture_seed=SEED, verified=True, cache="warm; no forced flush")
                log.write(json.dumps(row) + "\n")
                log.flush()
                if r:
                    samples[label].append(row)
    for label, rows in samples.items():
        print(label, {key: round(statistics.median(row[key] for row in rows), 3)
                      for key in ("worker_ms", "stage_ms") if rows[0][key] is not None})


if __name__ == "__main__":
    main()
