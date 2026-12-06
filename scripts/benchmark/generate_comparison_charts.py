"""Generate light and dark SVG benchmark comparison charts for README.md."""

from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
OUT_DIR = ROOT / "assets" / "charts"

# Exact same 5 scenarios in the exact same order on both panels (all 4 tools 5/5).
# FlashPeek v0.2.8 (2026-12-06, NSH 0.8.1): idle-open 3-trial medians (title ms / peak WS MB)
# with default persistent derivative cache enabled; see docs/benchmarks/windows-2026-12-06-perf-optimization.md.
SCENARIOS = [
    # (label, FlashPeek v0.2.8 (idle-open), QuickLook 4.5.0, PowerToys Peek 0.97.2, WinQuickLook 3.11.11)
    ("1,400-line TS", (113, 471, 851, 88), (119, 428, 572, 212)),
    ("Long Markdown", (84, 496, 853, 85), (118, 690, 413, 415)),
    ("32 MiB log", (112, 880, 849, 564), (109, 504, 848, 497)),
    ("12 MP PNG", (85, 453, 850, 132), (111, 517, 308, 477)),
    ("4K video", (113, 546, 876, 113), (221, 1202, 516, 686)),
]

LATENCY_ROWS = [(label, *lat) for label, lat, _ in SCENARIOS]
MEMORY_ROWS = [(label, *mem) for label, _, mem in SCENARIOS]

THEMES = {
    "light": {
        "bg": "#FFFFFF",
        "panel_bg": "#F8FAFC",
        "border": "#D0D7DE",
        "grid": "#E2E8F0",
        "text": "#1F2328",
        "muted": "#59636E",
        "preview": "#2563EB",
        "preview_text": "#1D4ED8",
        "quicklook": "#94A3B8",
        "peek": "#CBD5E1",
        "winquicklook": "#B0BAC5",
        "comp_text": "#57606A",
    },
    "dark": {
        "bg": "#0D1117",
        "panel_bg": "#161B22",
        "border": "#30363D",
        "grid": "#262C36",
        "text": "#E6EDF3",
        "muted": "#8B949E",
        "preview": "#60A5FA",
        "preview_text": "#93C5FD",
        "quicklook": "#6E7681",
        "peek": "#484F58",
        "winquicklook": "#58616B",
        "comp_text": "#9DA7B3",
    },
}


def fmt_val(v: float) -> str:
    if isinstance(v, float) and not v.is_integer():
        return f"{v:.1f}"
    return f"{int(round(v)):,}"


def render_panel(
    t: dict[str, str],
    title: str,
    unit: str,
    rows: list[tuple[str, float, float, float, float]],
    max_val: float,
    ticks: list[int],
    panel_x: int,
    panel_w: int,
) -> str:
    label_x = panel_x + 104
    plot_x = panel_x + 114
    plot_w = panel_w - 172
    top_y = 104
    row_h = 62
    bar_heights = (11, 8, 8, 8)
    bar_gap = 3
    group_h = sum(bar_heights) + bar_gap * (len(bar_heights) - 1)
    plot_h = len(rows) * row_h - 10

    parts = [
        f'<rect x="{panel_x}" y="68" width="{panel_w}" height="364" rx="10" '
        f'fill="{t["panel_bg"]}" stroke="{t["border"]}" stroke-width="1"/>',
        f'<text x="{panel_x + 16}" y="92" font-size="13" font-weight="600" '
        f'fill="{t["text"]}">{title} <tspan font-weight="400" fill="{t["muted"]}">({unit}, lower is better)</tspan></text>',
    ]

    for tick in ticks:
        tx = plot_x + (tick / max_val) * plot_w
        parts.append(
            f'<line x1="{tx:.1f}" y1="{top_y}" x2="{tx:.1f}" y2="{top_y + plot_h}" '
            f'stroke="{t["grid"]}" stroke-width="1" stroke-dasharray="2,3"/>'
        )
        parts.append(
            f'<text x="{tx:.1f}" y="{top_y + plot_h + 16}" text-anchor="middle" '
            f'font-size="10.5" fill="{t["muted"]}">{tick:,}</text>'
        )

    series_colors = [t["preview"], t["quicklook"], t["peek"], t["winquicklook"]]
    for idx, (label, v_prev, v_ql, v_peek, v_wql) in enumerate(rows):
        gy = top_y + 8 + idx * row_h
        mid_y = gy + group_h / 2 + 4
        parts.append(
            f'<text x="{label_x}" y="{mid_y:.1f}" text-anchor="end" '
            f'font-size="12" font-weight="500" fill="{t["text"]}">{label}</text>'
        )
        cy = gy
        for s_idx, val in enumerate((v_prev, v_ql, v_peek, v_wql)):
            bh = bar_heights[s_idx]
            bw = max(3.0, (val / max_val) * plot_w)
            fill = series_colors[s_idx]
            is_preview = s_idx == 0
            txt_fill = t["preview_text"] if is_preview else t["comp_text"]
            weight = "800" if is_preview else "400"
            fsize = "11" if is_preview else "10"
            parts.append(
                f'<rect x="{plot_x}" y="{cy}" width="{bw:.1f}" height="{bh}" rx="3" fill="{fill}"/>'
            )
            parts.append(
                f'<text x="{plot_x + bw + 6:.1f}" y="{cy + bh - 1.5:.1f}" font-size="{fsize}" '
                f'font-weight="{weight}" fill="{txt_fill}">{fmt_val(val)}</text>'
            )
            cy += bh + bar_gap

    return "\n  ".join(parts)


def render_svg(theme_name: str) -> str:
    t = THEMES[theme_name]
    left = render_panel(
        t, "Open Latency", "ms", LATENCY_ROWS, 1000, [0, 250, 500, 750, 1000], 16, 466
    )
    right = render_panel(
        t, "Memory Usage", "MB", MEMORY_ROWS, 1300, [0, 300, 600, 900, 1200], 498, 466
    )

    return f'''<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 980 478" width="980" height="478" role="img" aria-label="FlashPeek vs QuickLook vs PowerToys Peek vs WinQuickLook benchmark comparison">
  <style>
    text {{ font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", Helvetica, Arial, sans-serif; font-variant-numeric: tabular-nums; }}
  </style>
  <rect x="0.5" y="0.5" width="979" height="477" rx="12" fill="{t["bg"]}" stroke="{t["border"]}" stroke-width="1"/>

  <!-- Header & Legend -->
  <text x="20" y="34" font-size="15.5" font-weight="700" fill="{t["text"]}">Windows 11 Benchmark Comparison</text>
  <text x="20" y="52" font-size="11.5" fill="{t["muted"]}">Same-machine medians · Same scenario order · Lower is better</text>

  <g transform="translate(418, 23)">
    <rect x="0" y="0" width="13" height="13" rx="3" fill="{t["preview"]}"/>
    <text x="19" y="11" font-size="12.5" font-weight="800" fill="{t["preview_text"]}">FlashPeek v0.2.8</text>
    <rect x="128" y="1" width="11" height="11" rx="2.5" fill="{t["quicklook"]}"/>
    <text x="145" y="10.5" font-size="11.5" fill="{t["muted"]}">QuickLook 4.5.0</text>
    <rect x="252" y="1" width="11" height="11" rx="2.5" fill="{t["peek"]}"/>
    <text x="269" y="10.5" font-size="11.5" fill="{t["muted"]}">PowerToys Peek 0.97.2</text>
    <rect x="412" y="1" width="11" height="11" rx="2.5" fill="{t["winquicklook"]}"/>
    <text x="429" y="10.5" font-size="11.5" fill="{t["muted"]}">WinQuickLook 3.11.11</text>
  </g>

  <!-- Left Panel: Latency -->
  {left}

  <!-- Right Panel: Memory -->
  {right}

  <!-- Footnotes -->
  <text x="20" y="452" font-size="11" fill="{t["muted"]}">Idle resident (WS / private): <tspan font-weight="800" fill="{t["preview_text"]}">FlashPeek 61.8 / 28.1 MB</tspan> (Low-mem / Smart: 8.3 / 1.5 MB) · QuickLook 115.9 / 85.5 MB · Peek 104.7 / 78.4 MB · WinQuickLook 129.8 / 97.0 MB</text>
  <text x="20" y="468" font-size="10.5" fill="{t["muted"]}">Note: <tspan font-weight="700" fill="{t["text"]}">FlashPeek v0.2.8</tspan> (2026-12-06, NSH 0.8.1) idle-open medians with persistent cache (warm reopen 34 ms; memory = peak WS). WinQuickLook via Explorer hotkey (raw Markdown).</text>
</svg>
'''


def main() -> None:
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    for theme in ("light", "dark"):
        target = OUT_DIR / f"benchmark-comparison-{theme}.svg"
        target.write_text(render_svg(theme), encoding="utf-8")
        print(f"Wrote {target}")


if __name__ == "__main__":
    main()
