"""Summarize two matched Windows runner blocks per version."""
import argparse
from collections import Counter
import json
import hashlib
import math
import os
from pathlib import Path
from statistics import median


ESC_SAMPLE_MS = 300
ESC_MAX_LATENESS_MS = 25


def timed_escape_sample(row):
    elapsed = row.get("after_300ms_elapsed_ms")
    return (row["close_method"] == "viewer-escape" and row.get("after_300ms") is not None
            and type(elapsed) in (int, float) and ESC_SAMPLE_MS <= elapsed < ESC_SAMPLE_MS + ESC_MAX_LATENESS_MS)


def quantiles(values):
    values = sorted(values)
    return median(values), values[math.ceil(.95 * len(values)) - 1] if len(values) >= 20 else None


def table(root, expected):
    grouped = {}
    idle = {}
    closing = {}
    for side in ("baseline", "candidate"):
        rows = []
        idle[side] = []
        for part in (1, 2):
            report = json.loads((root / f"{side}-{part}" / "probe.json").read_text(encoding="utf-8"))
            if report["status"] != "tested" or not report["guard_verified"]:
                raise ValueError(f"Incomplete desktop block: {side}-{part}")
            rows.extend(report["trials"])
            idle[side].append(report["idle"])
        grouped[side] = {name: [row for row in rows if row["fixture"] == name]
                         for name in ("flashpeek-probe-0.png", "flashpeek-probe-1.png")}
        if any(len(case) != expected for case in grouped[side].values()):
            raise ValueError(f"Wrong coverage: {side}")
        closing[side] = Counter(row["close_method"] for row in rows)
    lines = ["| Fixture / measure | Old p50 / p95 | New p50 / p95 | Paired median Δ |",
             "| --- | ---: | ---: | ---: |"]
    coverage = []
    def f(v):
        return "—" if v is None else f"{v:.1f}"
    for name in grouped["baseline"]:
        a, b = (grouped[side][name] for side in ("baseline", "candidate"))
        usable = [sum(timed_escape_sample(row) for row in side) for side in (a, b)]
        coverage.append(f"{name}: {usable[0]}/{expected} old, {usable[1]}/{expected} new")
        metrics = [("verified screen (ms)", lambda x: x["pixels_verified_ms"])]
        for key in ("private_bytes", "working_set_bytes"):
            metrics.append((f"observed peak {key} (MiB)",
                            lambda x, k=key: x["sampled_peak"][k] / (1 << 20)))
            if usable == [expected, expected]:
                metrics.append((f"Esc+{ESC_SAMPLE_MS} ms sample {key} (MiB)",
                                lambda x, k=key: x["after_300ms"][k] / (1 << 20)))
        for label, get in metrics:
            av, bv = [get(x) for x in a], [get(x) for x in b]
            qa, qb = (quantiles(v) for v in (av, bv))
            delta = median(y - x for x, y in zip(av, bv))
            lines.append(f"| {name} · {label} | {f(qa[0])} / {f(qa[1])} | "
                         f"{f(qb[0])} / {f(qb[1])} | {delta:+.1f} |")
    for key in ("private_bytes", "working_set_bytes"):
        a, b = (median(r[key] / (1 << 20) for r in idle[side]) for side in ("baseline", "candidate"))
        lines.append(f"| Listener idle {key} (MiB, two blocks) | {a:.1f} / — | {b:.1f} / — | {b-a:+.1f}* |")
    counts = "; ".join(f"{side} {dict(v)}" for side, v in closing.items())
    lines.extend(["", f"Close methods: {counts}.", "",
                  f"Usable Esc+{ESC_SAMPLE_MS} ms samples: {'; '.join(coverage)}. "
                  f"Memory is compared only when every attempt used Esc without fallback and sampling began within "
                  f"{ESC_MAX_LATENESS_MS} ms after the deadline. Actual offsets and sampling durations are in the raw blocks.",
                  "* Listener idle change is the difference of block medians."])
    return lines


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("root", type=Path)
    p.add_argument("baseline")
    p.add_argument("candidate")
    p.add_argument("trials", type=int)
    a = p.parse_args()
    body = ["# FlashPeek hosted desktop benchmark", "",
            f"Old: `{a.baseline}`; new: `{a.candidate}`.", "",
            f"Image: `{os.getenv('ImageVersion', 'unknown')}`; CPU: `{os.getenv('PROCESSOR_IDENTIFIER', 'unknown')}`; "
            f"{a.trials} paired attempts per fixture. Two synthetic PNGs, tagged test-only Explorer Space, "
            "screen capture plus polling. Memory peaks are samples of executable processes in the isolated package, not a system-wide or physical PC result.",
            "", *table(a.root, a.trials)]
    manifest = {}
    for side in ("baseline", "candidate"):
        for block in (1, 2):
            files = a.root / f"{side}-{block}" / "fixtures"
            hashes = {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(files.glob("*.png"))}
            if not manifest:
                manifest = hashes
            if hashes != manifest or len(hashes) != 2:
                raise ValueError("Fixture bytes differ between desktop blocks")
    metadata = dict(schema=2, mode="hosted-desktop-test-space", baseline=a.baseline, candidate=a.candidate,
                    trials=a.trials, image=os.getenv("ImageVersion"), cpu=os.getenv("PROCESSOR_IDENTIFIER"),
                    esc_sample_ms=ESC_SAMPLE_MS, esc_max_lateness_ms=ESC_MAX_LATENESS_MS,
                    fixtures=manifest, block_order=["baseline-1", "candidate-1", "candidate-2", "baseline-2"])
    (a.root / "metadata.json").write_text(json.dumps(metadata, indent=2), encoding="utf-8")
    report = "\n".join(body) + "\n"
    (a.root / "summary.md").write_text(report, encoding="utf-8")
    if os.getenv("GITHUB_STEP_SUMMARY"):
        Path(os.environ["GITHUB_STEP_SUMMARY"]).write_text(report, encoding="utf-8")
    # The report is already in the UTF-8 artifact and Actions summary. A
    # redirected Windows console may not support its delta and dash symbols.
    print("Desktop comparison complete: summary.md")


if __name__ == "__main__":
    main()
