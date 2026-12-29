"""Render both README tables and SVGs from the unified preview benchmark export."""

import argparse
import csv
import math
from decimal import Decimal, ROUND_HALF_UP
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / "docs/benchmarks/preview-v1/current.csv"
OUT_DIR = ROOT / "assets/charts"
APPS = ("FlashPeek", "WinQuickLook", "QuickLook", "PowerToys Peek")
VIDEO = "video-4k.mp4"
FILES = (
    ("small.txt", "Small text"),
    ("code.ts", "1,400-line TS"),
    ("reading.md", "Long Markdown"),
    ("log-32m.log", "32 MiB log"),
    ("03-table-03-large-many-rows.csv", "Large CSV"),
    ("large.png", "12 MP PNG"),
    ("06-image-04-xlarge-6000x4000-entropy.jpg", "24 MP JPEG"),
    ("document.pdf", "PDF"),
    ("09-docx-03-large-field-report.docx", "Large DOCX"),
    ("10-xlsx-03-large-station-data.xlsx", "Large XLSX"),
    ("14-archive-03-large-field-bundle.tar.gz", "TAR.GZ"),
    (VIDEO, "4K MP4"),
)
# Keep the original README frame: readme-screenshots.mjs also reads its stroke.
THEMES = {
    # background, border, panel, idle inset, grid, text, secondary text, bars in legend order
    "light": ("#FFFFFF", "#E4E4E7", "#FAFAFA", "#F1F1F4", "#DCDCE2", "#111115",
              "#52525B", ("#18181B", "#878791", "#AAAAB4", "#CECED5")),
    "dark": ("#09090B", "#27272A", "#111113", "#1A1A1E", "#303035", "#FAFAFA",
             "#B9B9C3", ("#FAFAFA", "#888892", "#62626D", "#43434D")),
}


def load_values(path: Path) -> dict:
    values = {}
    with path.open(encoding="utf-8-sig", newline="") as stream:
        for row in csv.DictReader(stream):
            key = row["app"], row["file"]
            if key[0] not in APPS:
                continue
            if key in values:
                raise ValueError(f"Duplicate result: {key}")
            values[key] = {"status": row["status"]}
            for metric in ("ws_mib", "body_ms", "first_ms", "private_mib", "source_ms"):
                raw = row[metric].strip()
                if raw:
                    value = float(raw)
                    if not math.isfinite(value) or value < 0:
                        raise ValueError(f"Invalid {metric} for {key}: {raw}")
                    values[key][metric] = value
    # Missing readings are valid; a missing app/file row points to a bad export.
    for filename, _ in (("idle", ""), *FILES):
        for app in APPS:
            if (app, filename) not in values:
                raise ValueError(f"Missing row: {app}, {filename}")
    return values


def display(value: float) -> str:
    return str(Decimal(str(value)).quantize(Decimal("0.1"), rounding=ROUND_HALF_UP))


def missing(data: dict, zh=False) -> str:
    status = data["status"]
    if "metadata:" in status:
        return "仅属性卡" if zh else "Info only"
    if status == "no-window:3":
        return "未弹窗" if zh else "No window"
    if "source:" in status:
        return "源文" if zh else "Source only"
    if "verified-file:1" in status or "ok:1" in status:
        return "仅 1 次有效" if zh else "1 valid run"
    if "unverified:" in status:
        return "未核实" if zh else "Unverified"
    return "数据不足" if zh else "Insufficient data"


def latency_metric(name: str) -> str:
    return "first_ms" if name == VIDEO else "body_ms"


def render_table(values: dict, zh: bool) -> str:
    names = ["FlashPeek（智能模式）" if zh else "FlashPeek (Smart)", *APPS[1:]]
    captions = {"1,400-line TS": "1,400 行 TS", "32 MiB log": "32 MiB 日志",
                "Small text": "小文本", "Long Markdown": "长 Markdown",
                "4K MP4": "4K MP4（预览首帧）", "Idle working set": "待机工作集",
                "Idle private memory": "待机私有内存", "Large CSV": "大型 CSV",
                "Large DOCX": "大型 DOCX", "Large XLSX": "大型 XLSX"}

    def row(cells):
        return "| " + " | ".join(cells) + " |"

    def reading(data, metric):
        if metric in data:
            unit = "ms" if metric.endswith("_ms") else "MiB"
            return f"{display(data[metric])} {unit}"
        if metric == "body_ms" and "source_ms" in data:
            suffix = "（源文）" if zh else " (source)"
            return f"{display(data['source_ms'])} ms{suffix}"
        return missing(data, zh)

    lines = [row(["测试项目" if zh else "Benchmark", *names]), row([":---"] + ["---:"] * len(APPS))]
    for name, caption in (("idle", "Idle working set"), ("idle", "Idle private memory"), *FILES):
        if name == "idle":
            metrics = ("ws_mib" if caption == "Idle working set" else "private_mib",)
        else:
            metrics = (latency_metric(name), "private_mib")
        cells = [captions.get(caption, caption) if zh else "4K MP4 (first preview frame)" if name == VIDEO else caption]
        for app in APPS:
            readings = [reading(values[app, name], metric) for metric in metrics]
            cell = " / ".join(dict.fromkeys(readings))
            cells.append(f"**{cell}**" if app == "FlashPeek" else cell)
        lines.append(row(cells))
    return "\n".join(lines)


def common_samples(values):
    """Keep only complete, like-for-like groups on the compact chart."""
    return [(name, label) for name, label in FILES if
            all(latency_metric(name) in values[app, name] and "private_mib" in values[app, name]
                for app in APPS)]


def update_readmes(values: dict) -> None:
    start, end = "<!-- preview-v1:start -->", "<!-- preview-v1:end -->"
    for filename in ("README.md", "README.zh-CN.md"):
        path = ROOT / filename
        source = path.read_text(encoding="utf-8")
        if source.count(start) != 1 or source.count(end) != 1 or source.index(end) < source.index(start):
            raise ValueError(f"Invalid benchmark markers in {filename}")
        before, after = source.split(start)[0], source.split(end)[1]
        table = render_table(values, filename == "README.zh-CN.md")
        updated = f"{before}{start}\n{table}\n{end}{after}"
        if source != updated:
            path.write_bytes(updated.encode("utf-8"))


def render_svg(theme: str, values: dict) -> str:
    bg, border, panel, inset, grid, ink, muted, bars = THEMES[theme]
    out = [
        '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1000 734" width="1000" height="734" '
        'role="img" aria-labelledby="title desc">',
        '<title id="title">FlashPeek · Windows 11 preview benchmark</title>',
        '<desc id="desc">Lower is better. Each badge compares FlashPeek with the lowest '
        'median among the three other apps for that metric and file.</desc>',
        '<style>text {font-family: "Segoe UI", Arial, sans-serif; font-variant-numeric: tabular-nums}</style>',
        f'<rect x="0.5" y="0.5" width="999" height="733" rx="14" fill="{bg}" stroke="{border}" stroke-width="1"/>',
    ]

    def label(x, y, text, size=12, weight=400, color=ink, anchor="start"):
        out.append(f'<text x="{x:.2f}" y="{y:.2f}" text-anchor="{anchor}" font-size="{size}" '
                   f'font-weight="{weight}" fill="{color}">{text}</text>')

    common = common_samples(values)
    if not common:
        raise ValueError("No file has all four comparable readings")

    def draw_panel(y, memory):
        groups = [("idle", "Idle · WS"), *common] if memory else common
        rows = []
        for name, caption in groups:
            metric = "ws_mib" if name == "idle" else "private_mib" if memory else latency_metric(name)
            rows.append((name, caption, metric, [values[app, name].get(metric) for app in APPS]))
        left, right, top, bottom = 34, 966, y + 85, y + 260
        slot = (right - left) / len(rows)
        pitch = min(64, int((slot - 46) / 4.5))
        width = int(.78 * pitch)
        out.append(f'<rect x="24" y="{y}" width="952" height="298" rx="12" fill="{panel}" stroke="{border}"/>')
        label(42, y + 28, "Memory usage" if memory else "Open latency", 15, 700)
        if memory:
            label(158, y + 28, "MiB  ·  Cold idle working set and private memory 500 ms after Space", 12, color=muted)
            out.append(f'<rect x="{left+2}" y="{y+39}" width="{slot-4:.2f}" height="251" '
                       f'rx="9" fill="{inset}" stroke="{grid}"/>')
        else:
            label(145, y + 28, "ms  ·  Space to 90% content match for static files or first preview frame for MP4", 12, color=muted)
        label(956, y + 28, "Separate scales per group  ·  Lower is better", 12, 500, muted, "end")
        for i, (name, caption, metric, row) in enumerate(rows):
            # Each file is its own linear plot: slow outliers must not collapse other groups.
            step = next(n for n in (25, 50, 100, 150, 200, 250, 350, 500, 750, 1000,
                                    1500, 2000, 2500, 3000, 4000, 5000) if n*4 >= max(row))
            axis = left + i*slot + 45
            end = left + (i+1)*slot - 11
            cx = (axis + end) / 2
            for tick in range(5):
                ty = bottom - tick * (bottom-top) / 4
                dashed = ' stroke-dasharray="2 3"' if tick else ""
                out.append(f'<path d="M{axis:.2f} {ty:.2f} H{end:.2f}" stroke="{grid}"{dashed}/>')
                label(axis-5, ty+4, f"{step*tick:,}", 10, 400, muted, "end")
            label(cx, bottom+22, caption, 12.5, 600, ink, "middle")
            for j, v in enumerate(row):
                x = cx + (j - 1.5) * pitch
                # All four apps share the scale within a group.
                height = v * (bottom - top) / (step * 4)
                radius = min(3.5, height / 2)
                out.append(f'<rect x="{x-width/2:.2f}" y="{bottom-height:.3f}" width="{width}" '
                           f'height="{height:.3f}" rx="{radius:.3f}" fill="{bars[j]}">'
                           f'<title>{caption} · {APPS[j]}: {display(v)} {"MiB" if memory else "ms"}</title></rect>')
                label(x, bottom-height-6, display(v), 11.5 if j == 0 else 10.5,
                      700 if j == 0 else 500, ink if j == 0 else muted, "middle")

            peers = [(v, app) for v, app in zip(row[1:], APPS[1:]) if v is not None]
            if row[0] is None or not peers:
                continue
            best, app = min(peers)
            if best <= 0:
                continue
            delta = (row[0] - best) / best
            badge = f"{display(abs(delta) * 100)}% {'less' if delta < 0 else 'more'}" if delta else "Equal"
            out.append(f'<g><title>FlashPeek vs {app}: {badge}</title>'
                       f'<rect x="{cx-46:.2f}" y="{y+45}" width="92" height="21" rx="10.5" fill="{ink}"/>')
            label(cx, y+59.6, badge, 11.5, 700, bg, "middle")
            out.append("</g>")

    label(24, 32, "FlashPeek · Windows 11 Benchmark", 18, 700)
    label(24, 52, "Preview v1.1  ·  100 Hz  ·  Same PC  ·  Three attempts per file", 12, color=muted)
    for j, (app, x) in enumerate(zip(APPS, (488, 636, 751, 844))):
        out.append(f'<rect x="{x}" y="27" width="13" height="13" rx="3" fill="{bars[j]}"/>')
        label(x+19, 38, app if j else "FlashPeek (Smart)", 12, 500 if j else 700, ink if not j else muted)
    draw_panel(69, False)
    draw_panel(383, True)
    label(24, 702, "Measured after Explorer prewarming. MP4 timing ends at the first nonblank preview frame, not playback.", 12, 500, ink)
    label(24, 721, "Percentages compare FlashPeek with the lowest other median in each group. PowerToys Peek includes its host.", 11.5, color=muted)
    return "\n".join([*out, "</svg>", ""])


def render_details(theme: str, values: dict) -> str:
    """Use one zero-based scale per section, excluding source-only previews."""
    bg, border, panel, inset, grid, ink, muted, _ = THEMES[theme]
    accent = "#007767" if theme == "light" else "#5EEAD4"
    track = "#E5E7EB" if theme == "light" else "#303139"
    other = "#818998" if theme == "light" else "#9FA6B5"
    sections = [
        ("Cold standby", "MiB", [("idle", "Working set", "ws_mib"),
                                ("idle", "Private memory", "private_mib")]),
        ("Open latency", "ms  ·  90% content match for static files",
         [(name, "4K MP4 · first frame" if name == VIDEO else caption,
           latency_metric(name)) for name, caption in FILES]),
        ("Private memory", "MiB  ·  500 ms after Space",
         [(name, caption, "private_mib") for name, caption in FILES]),
    ]
    height = 90 + sum(74 + 38 * len(rows) for _, _, rows in sections) + 70
    out = [
        f'<svg xmlns="http://www.w3.org/2000/svg" width="1000" height="{height}" '
        f'viewBox="0 0 1000 {height}" role="img" aria-labelledby="title desc">',
        '<title id="title">Preview v1.1 · Full Windows 11 results</title>',
        '<desc id="desc">Cold standby, opening time and private memory for twelve files. '
        'Only confirmed matching previews are plotted. Source-only timings are separate.</desc>',
        '<style>text {font-family:"Segoe UI",Arial,sans-serif;font-variant-numeric:tabular-nums}</style>',
        f'<rect x="0.5" y="0.5" width="999" height="{height-1}" rx="14" fill="{bg}" stroke="{border}" stroke-width="1"/>',
    ]

    def label(x, y, text, size=15, color=ink, weight=400, anchor="start"):
        out.append(f'<text x="{x}" y="{y}" fill="{color}" font-size="{size}" '
                   f'font-weight="{weight}" text-anchor="{anchor}">{text}</text>')

    label(24, 36, "Preview v1.1  ·  Full results", 23, ink, 700)
    label(975, 35, "Windows 11   /   100 Hz   /   3 attempts per file", 15, muted, 500, "end")
    label(24, 65, "12 files  ·  Same PC  ·  Lower is better  ·  Each row uses a separate linear scale from zero", 15, muted)
    y = 90
    for title, unit, rows in sections:
        out.append(f'<rect x="16" y="{y}" width="968" height="35" fill="{inset}" rx="7"/>')
        label(28, y+24, title, 17, ink, 700)
        label(971, y+23, unit, 14, muted, 500, "end")
        label(28, y+60, "Metric" if title == "Cold standby" else "File", 15, muted, 600)
        for i, app in enumerate(APPS):
            label(195+i*197, y+60, app if i else "FlashPeek (Smart)", 15, ink if i else accent, 700)
        y += 68
        for idx, (name, caption, metric) in enumerate(rows):
            if idx % 2 == 0:
                out.append(f'<rect x="16" y="{y}" width="968" height="38" rx="4" fill="{panel}"/>')
            label(28, y+24, caption, 15, ink, 500)
            ceiling = max((values[app, name].get(metric, 0) for app in APPS), default=0) or 1
            for i, app in enumerate(APPS):
                x = 195+i*197
                data = values[app, name]
                if metric not in data:
                    status = missing(data)
                    if metric == "body_ms" and "source_ms" in data:
                        status = f"{display(data['source_ms'])} ms (source)"
                    label(x, y+24, status, 14, muted)
                    continue
                value = data[metric]
                for width, color in [(107, track), (107 * value / ceiling, other if i else accent)]:
                    out.append(f'<rect x="{x}" y="{y+16}" width="{width:.3f}" height="6" rx="2" fill="{color}"/>')
                label(x+174, y+24, display(value), 15, ink if i else accent, 600, "end")
            y += 38
        y += 6
    label(24, y+23, "No window = no preview before timeout. Info only = file properties. Neither is treated as a successful open.", 14, ink, 500)
    label(24, y+48, "4K uses the first nonblank preview frame, not playback. Peek includes its host. WinQuickLook shows Markdown source.", 14, muted)
    return "\n".join([*out, "</svg>", ""])


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--csv", type=Path, default=SOURCE)
    parser.add_argument("--output-dir", type=Path, default=OUT_DIR)
    args = parser.parse_args()
    if args.csv.resolve() != SOURCE.resolve() and args.output_dir.resolve() == OUT_DIR.resolve():
        parser.error("Use a separate --output-dir for non-public data.")
    values = load_values(args.csv)
    if args.output_dir.resolve() == OUT_DIR.resolve():
        update_readmes(values)
    args.output_dir.mkdir(parents=True, exist_ok=True)
    for theme in THEMES:
        for stem, render in (("comparison", render_svg), ("details", render_details)):
            target = args.output_dir / f"benchmark-{stem}-{theme}.svg"
            target.write_bytes(render(theme, values).encode("utf-8"))
            print(f"Wrote {target}")


if __name__ == "__main__":
    main()
