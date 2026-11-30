"""Generate dashboard data from locally supplied archives in docs/benchmarks/."""
from collections import Counter, defaultdict
import argparse
import hashlib
import json
import math
from pathlib import Path
from statistics import median

ROOT = Path(__file__).resolve().parents[2]
RAW = ROOT / "docs/benchmarks"
OUT = ROOT / "docs/benchmark-dashboard/data.js"
METRICS = {
    "title_ms": ["窗口标题出现", "ms"],
    "client_pixels_ms": ["首个已验证客户端像素", "ms"],
    "preview_internal_ready_ms": ["内部 ready", "ms"],
    "peak_private_bytes": ["进程树峰值专用内存", "MB"],
    "peak_working_set_bytes": ["进程树峰值工作集", "MB"],
    "idle_private_bytes": ["空闲专用内存", "MB"],
    "idle_working_set_bytes": ["空闲工作集", "MB"],
    "after_dismiss_working_set_bytes": ["关闭后工作集", "MB"],
}
DESKTOP = (
    ("v1", "windows-2026-11-28-main", "11-28 主对照", "历史 v1", None, "windows-2026-11-28"),
    ("v1-after", "windows-2026-11-28-after", "11-28 优化后", "历史 v1", None, "windows-2026-11-28-after"),
    ("v3-before", "windows-2026-11-29", "11-30 00:35", "正式包请求链", None, "windows-2026-11-29"),
    ("v3", "windows-2026-11-30", "11-30 02:09", "正式包请求链", None, "windows-2026-11-30"),
    ("v3-after", "windows-2026-11-30-after", "11-30 05:12", "隔离桌面请求链", "main", "windows-2026-11-30-after"),
    ("pixels", "windows-2026-11-30-after", "11-30 像素专项", "隔离桌面请求链", "pixel-sweep", "windows-2026-11-30-after"),
    ("winquicklook", "windows-2026-11-30-winquicklook", "11-30 WinQuickLook", "Explorer → 可见标题", None, "windows-2026-11-30-winquicklook"),
)


def load_jsonl(path):
    with path.open(encoding="utf-8-sig") as f:
        return [json.loads(row) for row in f if row.strip()]


def number(value):
    return type(value) in (float, int) and math.isfinite(value)


def stats(values, byte=False):
    usable = [v for v in values if number(v)]
    div = 1e6 if byte else 1
    return {"value": round(median(usable) / div, 4) if usable else None,
            "n": len(usable), "total": len(values), "max": round(max(usable) / div, 4) if usable else None}


def relative(path):
    return "../benchmarks/" + path.relative_to(RAW).as_posix()


def desktop():
    result = []
    for ident, stem, name, cohort, series, report in DESKTOP:
        path = RAW / (stem + ".jsonl")
        if not path.is_file():
            continue
        records = [r for r in load_jsonl(path) if r.get("series") == series]
        head = next((r for r in records if r.get("type") == "run"), None)
        if head is None and not records:
            continue
        if head is None:
            raise ValueError(f"Missing run header in {path} (series={series!r})")
        grouped = defaultdict(list)
        for row in records:
            if "lane" not in row or "app" not in row:
                continue
            product = {"Preview": "FlashPeek", "Peek": "PowerToys Peek"}.get(row["app"], row["app"])
            if ident == "v1" and row["lane"] == "idle" and product in {"FlashPeek", "PowerToys Peek"}:
                # Raw zeros there denote an inactive preview request, not the
                # app's idle memory. Use dedicated listener/UI readings below.
                continue
            row = dict(row)
            if "idle" in row:
                for field in ("private_bytes", "working_set_bytes"):
                    row["idle_" + field] = median(s[field] for s in row["idle"])
            grouped[(product, row["lane"], row.get("fixture") or "—")].append(row)

        if ident == "v1":
            for reading in head.get("preview_listener") or ():
                grouped[("FlashPeek", "idle", "—")].append({
                    "idle_private_bytes": reading["private_bytes"], "idle_working_set_bytes": reading["working_set_bytes"],
                    "status": "监听器专项"})
            standby = RAW / "windows-2026-11-28-peek-standby.jsonl"
            if standby.is_file():
                for r in load_jsonl(standby):
                    if r.get("lane") == "runner-standby":
                        grouped[("PowerToys Peek", "idle", "—")].append(dict(r, status="待机 UI 专项"))
        metrics = [{
            "product": product, "lane": lane, "fixture": fixture,
            "statuses": dict(Counter(r.get("status") or "未记录状态" for r in rows)),
            "metrics": {field: stats([r.get(field) for r in rows], field.endswith("_bytes"))
                        for field in METRICS if any(field in r for r in rows)}
        } for (product, lane, fixture), rows in sorted(grouped.items())]
        result.append(dict(id=ident, label=name, cohort=cohort, time=head["time"],
                           protocol=head.get("benchmark"), commit=head.get("preview_commit"),
                           version=head.get("preview_version"), dirty=head.get("working_tree_build"),
                           os=head.get("windows", head.get("os")), pollMs=head.get("poll_ms"),
                           hardware="Ryzen 9 7845HX · 约 32 GiB",
                           files=head.get("file_bytes", {}), result=metrics,
                           raw=relative(path), report=relative(RAW / (report + ".md"))))
    return result


def p95(values):
    ordered = sorted(values)
    return round(ordered[math.ceil(len(ordered) * .95) - 1], 4) if len(ordered) >= 20 else None


def hosted():
    result = []
    for path in sorted((RAW / "hosted").glob("*/metadata.json")):
        folder = path.parent
        meta = json.loads(path.read_text(encoding="utf-8"))
        if meta.get("mode") != "hosted-backend" or not folder.name.isdecimal():
            raise ValueError(f"Unknown hosted benchmark: {folder}")
        records = load_jsonl(folder / "samples.jsonl")
        grouped = defaultdict(dict)
        for r in records:
            if r["warmup"]:
                continue
            pair = grouped[(r["file"], r["trial"])]
            if r["side"] in pair or r["side"] not in {"baseline", "candidate"}:
                raise ValueError(f"Invalid pair identity in {folder}")
            pair[r["side"]] = r
        files = defaultdict(list)
        for (file, _), sides in grouped.items():
            files[file].append(sides)
        rows = []
        for file, pairs in sorted(files.items()):
            valid = [(p["baseline"]["ms"], p["candidate"]["ms"]) for p in pairs
                     if p.keys() == {"baseline", "candidate"}
                     and p["baseline"]["outcome"] == p["candidate"]["outcome"]
                     and valid_hosted_outcome(p["baseline"]["outcome"])
                     and number(p["baseline"]["ms"]) and number(p["candidate"]["ms"])]
            baseline, candidate = [list(values) for values in zip(*valid)] if valid else ([], [])
            delta = median(b-a for a, b in valid) if valid else None
            rows.append(dict(file=file, n=len(valid), total=meta["trials"],
                             baseline=stats(baseline)["value"], candidate=stats(candidate)["value"],
                             baselineP95=p95(baseline), candidateP95=p95(candidate),
                             delta=round(delta, 4) if delta is not None else None,
                             percent=round(100 * delta / median(baseline), 4) if valid and median(baseline) else None))
        result.append(dict(id=folder.name, baseline=meta["baseline"], candidate=meta["candidate"],
                           os=meta["os"], image=meta["image"], fixtures=len(rows),
                           metric="进程启动＋准备＋清理", paired=sum(r["n"] for r in rows),
                           attempted=sum(r["total"] for r in rows), rows=rows,
                           run=f"https://github.com/MaxMiksa/flashpeek/actions/runs/{folder.name}",
                           raw=relative(folder / "samples.jsonl"), metadata=relative(path),
                           report=relative(folder / "summary.md")))
    return result


def valid_hosted_outcome(outcome):
    return outcome.split(":", 1)[0] in {"body", "image", "media", "poster", "image-poster",
        "officeSlides", "officeSheets", "visualSource", "textPaging", "overview", "expected-fallback"}


def hosted_desktop():
    """Accept a deliberately paired desktop run; single capability probes stay source-only."""
    result = []
    for path in sorted((RAW / "hosted-desktop").glob("*/metadata.json")):
        meta = json.loads(path.read_text(encoding="utf-8"))
        if meta.get("mode") != "hosted-desktop-test-space":
            continue
        folder = path.parent
        if not folder.name.isdecimal():
            raise ValueError(f"Unexpected run ID: {folder.name}")
        counts = Counter()
        values = defaultdict(list)
        results = []
        for block in ("baseline-1", "candidate-1", "candidate-2", "baseline-2"):
            record = folder / block / "probe.json"
            if not record.exists():
                continue
            report = json.loads(record.read_text(encoding="utf-8"))
            if report.get("entry") != "test-only-explorer-space":
                raise ValueError(f"Bad measurement entry: {record}")
            side = block.split("-")[0]
            results.append(dict(name=block, status=report.get("status"), raw=relative(record),
                                sent=report.get("space_sent"), valid=len(report["trials"])))
            counts[side] += report.get("space_sent", 0)
            for trial in report["trials"]:
                memory = trial.get("sampled_peak", {})
                for metric, reading in (("pixels_verified_ms", trial.get("pixels_verified_ms")),
                                         ("peak_private_bytes", memory.get("private_bytes")),
                                         ("peak_working_set_bytes", memory.get("working_set_bytes"))):
                    values[(trial["fixture"], metric, side)].append(reading)
        rows = []
        for file, metric in sorted({(file, metric) for file, metric, _ in values}):
            a = stats(values[(file, metric, "baseline")], metric.endswith("_bytes"))
            b = stats(values[(file, metric, "candidate")], metric.endswith("_bytes"))
            rows.append(dict(file=file, metric=metric, baseline=a, candidate=b))
        result.append(dict(id=folder.name, baseline=meta["baseline"], candidate=meta["candidate"],
                           os=meta.get("os"), image=meta.get("image"), counts=dict(counts), rows=rows, blocks=results,
                           run=f"https://github.com/MaxMiksa/flashpeek/actions/runs/{folder.name}",
                           metadata=relative(path)))
    return result


def source_index():
    result = []
    for p in sorted(RAW.rglob("*")):
        if not p.is_file() or p.suffix not in {".jsonl", ".json", ".md"} or p.name == "README.md":
            continue
        body = p.read_bytes()
        result.append(dict(name=p.relative_to(RAW).as_posix(), url=relative(p),
                           bytes=len(body), sha256=hashlib.sha256(body).hexdigest()))
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="fail if generated data is stale")
    args = parser.parse_args()
    d = dict(schema=1, metrics=METRICS, desktop=desktop(), hosted=hosted(), hostedDesktop=hosted_desktop(), files=source_index())
    payload = "window.FLASHPEEK_BENCHMARKS = " + json.dumps(d, ensure_ascii=False, separators=(",", ":")) + ";\n"
    if args.check:
        if not OUT.exists() or OUT.read_text(encoding="utf-8") != payload:
            raise SystemExit("Dashboard data is stale. Run: python scripts/benchmark/build_dashboard.py")
    else:
        OUT.parent.mkdir(parents=True, exist_ok=True)
        OUT.write_text(payload, encoding="utf-8")


if __name__ == "__main__":
    main()
