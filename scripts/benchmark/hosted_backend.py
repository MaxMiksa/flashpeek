"""Paired Windows backend benchmark. Desktop rendering is deliberately out of scope."""
import argparse
from collections import Counter
import hashlib
import json
import locale
import math
import os
from pathlib import Path
import platform
import random
import statistics
import subprocess
import sys
import time

# Expected backend output, not the presence of a window or even a rendered pixel.
CASES = {
    "small.txt": "body", "code.ts": "body", "reading.md": "body", "table.md": "body",
    "log-8m.log": "textPaging", "log-32m.log": "textPaging",
    "small.png": "image", "large.png": "image", "large.jpg": "image",
    "oversize.jpg": "image", "orientation.jpg": "image", "document.pdf": "image",
    "document.docx": "body", "workbook.xlsx": "officeSheets", "slides.pptx": "officeSlides",
    "word97.doc": "body", "archive.zip": "zip", "folder-overview": "folder",
    "video-4k.mp4": "media", "video-4k-poster.mp4": "image", "audio.wav": "media",
    "broken.png": None, "unsupported.bin": None,
}
CONTENT = ("body", "image", "media", "poster", "officeSlides", "officeSheets", "visualSource", "textPaging")
OVERVIEW_COUNTS = ("files", "folders", "total", "skipped", "bytes", "packedBytes")
OVERVIEW_FLAGS = ("truncated", "timedOut", "listLimited")
SIDES = ("baseline", "candidate")
SEED = 60317


def decode(raw):
    for encoding in ("utf-8-sig", locale.getpreferredencoding(False), "oem"):
        try:
            return json.loads(raw.decode(encoding))
        except (LookupError, UnicodeError, json.JSONDecodeError):
            continue
    raise ValueError("Invalid JSON response")


def overview_details(overview):
    if not isinstance(overview, dict):
        return None
    entries = overview.get("entries")
    valid_rows = isinstance(entries, list) and all(isinstance(row, dict) for row in entries)
    return {**{key: overview.get(key) for key in ("kind", *OVERVIEW_FLAGS, *OVERVIEW_COUNTS)},
            "entryCount": len(entries) if isinstance(entries, list) else None,
            "partialEntries": sum(row.get("partial") is True for row in entries) if valid_rows else None}


def overview_outcome(details, kind):
    counts = (*OVERVIEW_COUNTS, "entryCount", "partialEntries")
    if (details is None or details["kind"] != kind
            or any(type(details[k]) is not bool for k in OVERVIEW_FLAGS)
            or any(type(details[k]) is not int or details[k] < 0 for k in counts)
            or details["total"] != details["files"] + details["folders"]
            or not 0 < details["entryCount"] <= details["total"]):
        return f"invalid-overview:{kind}"
    # Both synthetic catalogs fit within the listing cap. A folder lists only
    # top-level rows, whereas the ZIP lists the entire catalog.
    partial = (any(details[k] for k in OVERVIEW_FLAGS) or details["skipped"] or details["partialEntries"]
               or (kind == "zip" and details["entryCount"] != details["total"]))
    state = "incomplete-overview" if partial else "overview"
    signature = ",".join(f"{k}={int(details[k])}" for k in (*OVERVIEW_FLAGS, *counts))
    return f"{state}:{kind}:{signature}"


def outcome(data, key):
    if not isinstance(data, dict):
        return "invalid-response"
    notice = data.get("notice")
    code = str(notice.get("code", "")) if isinstance(notice, dict) else ""
    if not code.replace("-", "").isalnum() or not code.isascii():
        code = ""
    if key is None:
        return "expected-fallback:" + code if code and not any(data.get(k) for k in (*CONTENT, "overview")) else "unexpected-response"
    if key in ("folder", "zip"):
        if "overview" not in data:
            return "missing:overview" + (":" + code if code else "")
        return overview_outcome(overview_details(data["overview"]), key)
    if not data.get(key):
        return "missing:" + key + (":" + code if code else "")
    media = data.get("media")
    shape = media if key == "media" and isinstance(media, dict) else data
    dims = [shape.get(k) for k in ("width", "height")]
    presentation = "image-poster" if key == "image" and data.get("poster") else key
    return presentation + (":" + "x".join(map(str, dims)) if all(isinstance(n, int) for n in dims) else "")


def case_ok(state):
    # Legacy bare "overview" rows lack evidence that comparable work was done.
    return (state.startswith(("overview:folder:", "overview:zip:"))
            or state.split(":", 1)[0] in {*CONTENT, "image-poster", "expected-fallback"})


def run_case(build, fixture, staging, key):
    start = time.perf_counter()
    try:
        p = subprocess.run([str(build / "RequestTests.exe"), "--inspect", str(fixture), str(staging),
                            str(build / "FlashPeekMedia.exe")], capture_output=True, timeout=15,
                           creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
    except subprocess.TimeoutExpired:
        return dict(outcome="timeout", ms=(time.perf_counter() - start) * 1000)
    elapsed = (time.perf_counter() - start) * 1000
    if p.returncode:
        return dict(outcome="exit:" + str(p.returncode), ms=elapsed)
    try:
        data = decode(p.stdout)
    except ValueError:
        return dict(outcome="invalid-response", ms=elapsed)
    row = dict(outcome=outcome(data, key), ms=elapsed)
    if isinstance(data, dict) and "overview" in data:
        row["overview"] = overview_details(data["overview"])
    return row


def plan(cases, trials):
    rng = random.Random(SEED)
    first = {name: rng.randrange(2) for name in cases}
    for trial in range(trials):
        order = list(cases)
        rng.shuffle(order)
        for name in order:
            sides = SIDES if (trial + first[name]) % 2 == 0 else SIDES[::-1]
            yield trial + 1, name, sides


def p95(values):
    return sorted(values)[math.ceil(.95 * len(values)) - 1] if len(values) >= 20 else None


def summarize(rows, trials, names):
    lines = ["| Fixture | Valid comparable pairs / attempts | Baseline p50 / p95 (ms) | Candidate p50 / p95 (ms) | Paired median Δ (ms / %) | Observation |",
             "| --- | ---: | ---: | ---: | ---: | --- |"]
    def fmt(x):
        return "—" if x is None else f"{x:.1f}"
    comparable = 0
    for name in names:
        bucket = [r for r in rows if r["file"] == name and not r.get("warmup")]
        pairs = {i: {r["side"]: r for r in bucket if r["trial"] == i} for i in range(1, trials + 1)}
        valid = [(p["baseline"]["ms"], p["candidate"]["ms"]) for p in pairs.values()
                 if set(p) == set(SIDES) and case_ok(p["baseline"]["outcome"])
                 and p["baseline"]["outcome"] == p["candidate"]["outcome"]]
        comparable += len(valid)
        counts = {side: Counter(r["outcome"] for r in bucket if r["side"] == side) for side in SIDES}
        describe = "; ".join(f"{side}: " + ", ".join(f"{k} ×{v}" for k, v in sorted(c.items()))
                             for side, c in counts.items())
        if len(valid) != trials:
            # Never summarize partial successes as if the output were comparable.
            lines.append(f"| {name} | {len(valid)} / {trials} | — | — | — | Not comparable: {describe} |")
            continue
        a, b = map(list, zip(*valid))
        ma, mb = statistics.median(a), statistics.median(b)
        d = statistics.median(y - x for x, y in valid)
        tail_a, tail_b = p95(a), p95(b)
        label = "Review slowdown" if (d > max(5, ma * .10) or
            (tail_a is not None and tail_b - tail_a > max(10, tail_a * .20))) else "—"
        lines.append(f"| {name} | {len(valid)} / {trials} | {fmt(ma)} / {fmt(tail_a)} | "
                     f"{fmt(mb)} / {fmt(tail_b)} | {d:+.1f} / {d / ma:+.1%} | {label} |")
    return comparable, lines


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def main():
    p = argparse.ArgumentParser(description=__doc__)
    for arg in ("baseline", "candidate", "output"):
        p.add_argument("--" + arg, type=lambda s: Path(s).resolve(), required=True)
    for arg in ("baseline-sha", "candidate-sha"):
        p.add_argument("--" + arg, required=True)
    p.add_argument("--trials", type=int, choices=range(1, 41), default=20)
    p.add_argument("--smoke", action="store_true", help="Only validate the harness on text and PNG")
    args = p.parse_args()
    from fixtures import generate
    args.output.mkdir(parents=True, exist_ok=True)
    if any(p.name != "refs.json" for p in args.output.iterdir()):
        raise ValueError("Choose a fresh report directory")
    # Keep compiled code and generated inputs out of the published report.
    workspace = args.output.parent / (args.output.name + "-work")
    workspace.mkdir()
    fixtures = workspace / "fixtures"
    generate(fixtures, "ffmpeg")
    cases = {k: CASES[k] for k in ("small.txt", "large.png")} if args.smoke else CASES
    builds = {k: getattr(args, k) for k in SIDES}
    staging = {k: workspace / k for k in SIDES}
    for d in staging.values():
        d.mkdir()
    meta = dict(schema=2, mode="hosted-backend", smoke=args.smoke,
                baseline=args.baseline_sha, candidate=args.candidate_sha, os=platform.platform(),
                cpu=os.environ.get("PROCESSOR_IDENTIFIER"), python=platform.python_version(),
                image=os.environ.get("ImageVersion"), runner=os.environ.get("RUNNER_OS"),
                ffmpeg=subprocess.check_output(["ffmpeg", "-version"], text=True).splitlines()[0],
                seed=SEED, trials=args.trials, fixtures={f.relative_to(fixtures).as_posix(): digest(f)
                    for f in sorted(fixtures.rglob("*")) if f.is_file()},
                binaries={k: {f.name: digest(f) for f in v.glob("*.exe")} for k, v in builds.items()})
    (args.output / "metadata.json").write_text(json.dumps(meta, indent=2), encoding="utf-8")
    rows = []
    with (args.output / "samples.jsonl").open("x", encoding="utf-8") as raw:
        for trial, name, sides in plan(cases, args.trials + 1):
            for side in sides:
                result = run_case(builds[side], fixtures / name, staging[side], cases[name])
                row = dict(side=side, trial=trial - 1, file=name, warmup=trial == 1, **result)
                rows.append(row)
                raw.write(json.dumps(row) + "\n")
                raw.flush()
    comparable, table = summarize(rows, args.trials, cases)
    total = len(cases) * args.trials
    report = ["# FlashPeek Windows backend benchmark", "",
              f"Baseline: `{args.baseline_sha}`; candidate: `{args.candidate_sha}`.", "",
              f"Comparable pairs: **{comparable}/{total}**. Timed: request worker startup, preview preparation, and cleanup; **not** Explorer, viewer, first pixels, playback, or memory. Hosted runner variance may affect results; slowdown flags are advisory. P95 requires 20 samples.", "",
              "Overview timings require complete scans with matching counts and listing coverage. [Raw attempts](samples.jsonl) include the completeness flags and counts; see [metadata](metadata.json) for the environment and fixture hashes.", "", *table]
    body = "\n".join(report) + "\n"
    (args.output / "summary.md").write_text(body, encoding="utf-8")
    if os.environ.get("GITHUB_STEP_SUMMARY"):
        with Path(os.environ["GITHUB_STEP_SUMMARY"]).open("a", encoding="utf-8") as gh:
            gh.write(body)
    print(f"Comparable pairs: {comparable}/{total}")
    # No green result if one build cannot produce verified content even for basic text.
    text_rows = [r for r in rows if r["file"] == "small.txt" and not r["warmup"]]
    return 0 if text_rows and all(case_ok(r["outcome"]) for r in text_rows) and (not args.smoke or comparable == total) else 1


if __name__ == "__main__":
    sys.exit(main())
