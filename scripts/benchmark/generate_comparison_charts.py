"""Generate light and dark SVG benchmark comparison charts for README.md."""

from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
OUT_DIR = ROOT / "assets" / "charts"

LATENCY_ROWS = [
    ("Small text", 293, 475, 876),
    ("32 MiB log", 293, 880, 849),
    ("12 MP PNG", 268, 453, 850),
    ("PDF page 1", 292, 648, 853),
    ("4K video", 290, 546, 876),
]

MEMORY_ROWS = [
    ("Idle resident", 9.4, 115.9, 104.7),
    ("Small text", 84, 435, 467),
    ("32 MiB log", 88, 504, 848),
    ("PDF page 1", 102, 505, 508),
    ("4K video", 115, 1202, 516),
]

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
    rows: list[tuple[str, float, float, float]],
    max_val: float,
    ticks: list[int],
    panel_x: int,
    panel_w: int,
) -> str:
    label_x = panel_x + 96
    plot_x = panel_x + 106
    plot_w = panel_w - 166
    top_y = 104
    row_h = 52
    bar_h = 10
    bar_gap = 4
    plot_h = len(rows) * row_h - 8

    parts = [
        f'<rect x="{panel_x}" y="68" width="{panel_w}" height="324" rx="10" '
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

    series_colors = [t["preview"], t["quicklook"], t["peek"]]
    for idx, (label, v_prev, v_ql, v_peek) in enumerate(rows):
        gy = top_y + 8 + idx * row_h
        mid_y = gy + (3 * bar_h + 2 * bar_gap) / 2 + 4
        parts.append(
            f'<text x="{label_x}" y="{mid_y:.1f}" text-anchor="end" '
            f'font-size="12" font-weight="500" fill="{t["text"]}">{label}</text>'
        )
        for s_idx, val in enumerate((v_prev, v_ql, v_peek)):
            by = gy + s_idx * (bar_h + bar_gap)
            bw = max(3.0, (val / max_val) * plot_w)
            fill = series_colors[s_idx]
            txt_fill = t["preview_text"] if s_idx == 0 else t["comp_text"]
            weight = "600" if s_idx == 0 else "400"
            parts.append(
                f'<rect x="{plot_x}" y="{by}" width="{bw:.1f}" height="{bar_h}" rx="3" fill="{fill}"/>'
            )
            parts.append(
                f'<text x="{plot_x + bw + 6:.1f}" y="{by + 8.5:.1f}" font-size="10.5" '
                f'font-weight="{weight}" fill="{txt_fill}">{fmt_val(val)}</text>'
            )

    return "\n  ".join(parts)


def render_svg(theme_name: str) -> str:
    t = THEMES[theme_name]
    left = render_panel(
        t, "Open Latency", "ms", LATENCY_ROWS, 1000, [0, 250, 500, 750, 1000], 16, 466
    )
    right = render_panel(
        t, "Memory Usage", "MB", MEMORY_ROWS, 1300, [0, 300, 600, 900, 1200], 498, 466
    )

    return f'''<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 980 426" width="980" height="426" role="img" aria-label="Preview vs QuickLook vs PowerToys Peek benchmark comparison">
  <style>
    text {{ font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", Helvetica, Arial, sans-serif; font-variant-numeric: tabular-nums; }}
  </style>
  <rect x="0.5" y="0.5" width="979" height="425" rx="12" fill="{t["bg"]}" stroke="{t["border"]}" stroke-width="1"/>

  <!-- Header & Legend -->
  <text x="20" y="34" font-size="15.5" font-weight="700" fill="{t["text"]}">Windows 11 Benchmark Comparison</text>
  <text x="20" y="52" font-size="11.5" fill="{t["muted"]}">Same-machine medians · Lower is better</text>

  <g transform="translate(560, 24)">
    <rect x="0" y="0" width="12" height="12" rx="3" fill="{t["preview"]}"/>
    <text x="18" y="10" font-size="12" font-weight="600" fill="{t["text"]}">Preview v0.2.0</text>
    <rect x="122" y="0" width="12" height="12" rx="3" fill="{t["quicklook"]}"/>
    <text x="140" y="10" font-size="12" fill="{t["muted"]}">QuickLook 4.5.0</text>
    <rect x="256" y="0" width="12" height="12" rx="3" fill="{t["peek"]}"/>
    <text x="274" y="10" font-size="12" fill="{t["muted"]}">PowerToys Peek 0.97.2</text>
  </g>

  <!-- Left Panel: Latency -->
  {left}

  <!-- Right Panel: Memory -->
  {right}

  <!-- Footnote -->
  <text x="20" y="412" font-size="11" fill="{t["muted"]}">Preview warm reopen: 34.7 ms (title) / 45.7 ms (first frame) · Closes to 0 viewer processes (152 ms after heavy media; ~2.6 s after light text)</text>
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
