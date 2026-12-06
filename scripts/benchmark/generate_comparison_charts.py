"""Generate light and dark SVG benchmark comparison charts (Plan B: vertical cliff-drop) for README.md."""

from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
OUT_DIR = ROOT / "assets" / "charts"

# Smart mode standard mapping (per AGENTS.md):
# - Background idle memory: cold standby (tray listener only, 8.3 MB WS / 1.5 MB private)
# - File open latency: warm prewarmed open (Explorer in foreground, 2026-12-06 v0.2.8 medians)
# Order: FlashPeek (Smart) -> WinQuickLook -> QuickLook -> PowerToys Peek
# See docs/benchmarks/windows-2026-12-06-perf-optimization.md (Sections 3 & 5.3).
LATENCY_ROWS = [
    # (label, FlashPeek, WinQuickLook, QuickLook, PowerToys Peek, badge)
    ("1,400-line TS", 59, 88, 471, 851, "14× faster"),
    ("Long Markdown", 34, 85, 496, 853, "25× faster"),
    ("32 MiB log", 34, 564, 880, 849, "26× faster"),
    ("12 MP PNG", 34, 132, 453, 850, "25× faster"),
    ("4K video", 33, 113, 546, 876, "27× faster"),
]

MEMORY_ROWS = [
    # (label, FlashPeek, WinQuickLook, QuickLook, PowerToys Peek, badge)
    ("Idle (bg)", 8.3, 129.8, 115.9, 104.7, "16× less"),
    ("1,400-line TS", 119, 212, 428, 572, "4.8× less"),
    ("Long Markdown", 106, 415, 690, 413, "6.5× less"),
    ("32 MiB log", 114, 497, 504, 848, "7.4× less"),
    ("12 MP PNG", 100, 477, 517, 308, "5.2× less"),
    ("4K video", 257, 686, 1202, 516, "4.7× less"),
]

THEMES = {
    "light": {
        "bg": "#FFFFFF",
        "panel_bg": "#F8FAFC",
        "highlight_row": "#EFF6FF",
        "card_border": "#BFDBFE",
        "border": "#D8DEE4",
        "grid": "#E2E8F0",
        "text": "#0F172A",
        "muted": "#64748B",
        "fp_start": "#1D4ED8",
        "fp_end": "#3B82F6",
        "fp_text": "#1D4ED8",
        "badge_bg": "#DBEAFE",
        "badge_text": "#1E40AF",
        "wql": "#94A3B8",
        "ql": "#AEB8C4",
        "peek": "#CBD5E1",
        "comp_text": "#64748B",
    },
    "dark": {
        "bg": "#0D1117",
        "panel_bg": "#161B22",
        "highlight_row": "#132238",
        "card_border": "#1F3A5F",
        "border": "#30363D",
        "grid": "#262C36",
        "text": "#F0F6FC",
        "muted": "#8B949E",
        "fp_start": "#2563EB",
        "fp_end": "#60A5FA",
        "fp_text": "#60A5FA",
        "badge_bg": "#172E4F",
        "badge_text": "#93C5FD",
        "wql": "#6E7681",
        "ql": "#58616B",
        "peek": "#484F58",
        "comp_text": "#8B949E",
    },
}


def fmt(v: float) -> str:
    if isinstance(v, float) and not v.is_integer():
        return f"{v:.1f}"
    return f"{int(round(v)):,}"


def render_v_panel(
    t: dict[str, str],
    title: str,
    unit: str,
    rows: list[tuple[str, float, float, float, float, str]],
    max_val: float,
    ticks: list[int],
    py: int,
    ph: int,
    highlight_first: bool = False,
) -> str:
    px, pw = 24, 952
    plot_x = px + 56
    plot_w = pw - 76
    plot_top = py + 72
    plot_bottom = py + ph - 34
    plot_h = plot_bottom - plot_top

    out = [
        f'<rect x="{px}" y="{py}" width="{pw}" height="{ph}" rx="12" fill="{t["panel_bg"]}" stroke="{t["border"]}" stroke-width="1"/>',
        f'<text x="{px + 18}" y="{py + 28}" font-size="13.5" font-weight="700" fill="{t["text"]}">{title} <tspan font-weight="400" fill="{t["muted"]}">({unit}, lower is better)</tspan></text>',
    ]
    for tk in ticks:
        ty = plot_bottom - (tk / max_val) * plot_h
        dash = "" if tk == 0 else ' stroke-dasharray="2,3"'
        out.append(
            f'<line x1="{plot_x}" y1="{ty:.1f}" x2="{plot_x + plot_w}" y2="{ty:.1f}" stroke="{t["grid"]}" stroke-width="1"{dash}/>'
        )
        out.append(
            f'<text x="{plot_x - 8}" y="{ty + 3.5:.1f}" text-anchor="end" font-size="10" fill="{t["muted"]}">{tk:,}</text>'
        )

    n = len(rows)
    slot_w = plot_w / n
    bw = 24 if n == 5 else 20
    bgap = 5
    grp_w = bw * 4 + bgap * 3
    colors = ["url(#fpGradV)", t["wql"], t["ql"], t["peek"]]

    for i, (label, fp, wql, ql, pk, badge) in enumerate(rows):
        gx = plot_x + i * slot_w + (slot_w - grp_w) / 2
        cx_mid = gx + grp_w / 2
        if highlight_first and i == 0:
            out.append(
                f'<rect x="{gx - 10:.1f}" y="{plot_top - 30}" width="{grp_w + 20:.1f}" height="{plot_h + 56}" rx="8" fill="{t["highlight_row"]}" stroke="{t["card_border"]}" stroke-width="0.9"/>'
            )

        for s_idx, val in enumerate((fp, wql, ql, pk)):
            bh = max(6.0 if s_idx == 0 else 4.0, (val / max_val) * plot_h)
            bx = gx + s_idx * (bw + bgap)
            by = plot_bottom - bh
            is_fp = s_idx == 0
            out.append(f'<rect x="{bx:.1f}" y="{by:.1f}" width="{bw}" height="{bh:.1f}" rx="3.5" fill="{colors[s_idx]}"/>')
            out.append(
                f'<text x="{bx + bw / 2:.1f}" y="{by - 5:.1f}" text-anchor="middle" '
                f'font-size="{11.5 if is_fp else 9.5}" font-weight="{800 if is_fp else 500}" '
                f'fill="{t["fp_text"] if is_fp else t["comp_text"]}">{fmt(val)}</text>'
            )

        out.append(f'<rect x="{cx_mid - 36:.1f}" y="{py + 40}" width="72" height="19" rx="9.5" fill="{t["badge_bg"]}"/>')
        out.append(
            f'<text x="{cx_mid:.1f}" y="{py + 53}" text-anchor="middle" font-size="9.8" font-weight="700" fill="{t["badge_text"]}">{badge}</text>'
        )
        out.append(
            f'<text x="{cx_mid:.1f}" y="{plot_bottom + 20}" text-anchor="middle" font-size="11.5" '
            f'font-weight="{700 if (highlight_first and i == 0) else 600}" '
            f'fill="{t["fp_text"] if (highlight_first and i == 0) else t["text"]}">{label}</text>'
        )
    return "\n  ".join(out)


def render_svg(theme_name: str) -> str:
    t = THEMES[theme_name]
    W, H = 1000, 710
    top = render_v_panel(t, "Open Latency", "ms", LATENCY_ROWS, 1000, [0, 250, 500, 750, 1000], 68, 298, False)
    bot = render_v_panel(t, "Memory Usage", "MB", MEMORY_ROWS, 1300, [0, 300, 600, 900, 1200], 382, 298, True)

    return f'''<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {W} {H}" width="{W}" height="{H}" role="img" aria-label="FlashPeek vs WinQuickLook vs QuickLook vs PowerToys Peek benchmark comparison">
  <style>
    text {{ font-family: "Segoe UI", -apple-system, BlinkMacSystemFont, Helvetica, Arial, sans-serif; font-variant-numeric: tabular-nums; }}
  </style>
  <defs>
    <linearGradient id="fpGradH" x1="0%" y1="0%" x2="100%" y2="0%">
      <stop offset="0%" stop-color="{t["fp_start"]}"/>
      <stop offset="100%" stop-color="{t["fp_end"]}"/>
    </linearGradient>
    <linearGradient id="fpGradV" x1="0%" y1="100%" x2="0%" y2="0%">
      <stop offset="0%" stop-color="{t["fp_start"]}"/>
      <stop offset="100%" stop-color="{t["fp_end"]}"/>
    </linearGradient>
  </defs>
  <rect x="0.5" y="0.5" width="{W - 1}" height="{H - 1}" rx="14" fill="{t["bg"]}" stroke="{t["border"]}" stroke-width="1"/>

  <!-- Header & Legend -->
  <text x="24" y="34" font-size="16.5" font-weight="800" fill="{t["text"]}">FlashPeek v0.2.8 · Windows 11 Benchmark</text>
  <text x="24" y="52" font-size="11.5" fill="{t["muted"]}">Same-machine medians · Smart mode · Lower is better</text>

  <g transform="translate(510, 23)">
    <rect x="0" y="0" width="13" height="13" rx="3.5" fill="url(#fpGradH)"/>
    <text x="19" y="11" font-size="12" font-weight="800" fill="{t["fp_text"]}">FlashPeek (Smart)</text>
    <rect x="140" y="1" width="11" height="11" rx="2.5" fill="{t["wql"]}"/>
    <text x="156" y="10.5" font-size="11.5" fill="{t["muted"]}">WinQuickLook</text>
    <rect x="252" y="1" width="11" height="11" rx="2.5" fill="{t["ql"]}"/>
    <text x="268" y="10.5" font-size="11.5" fill="{t["muted"]}">QuickLook</text>
    <rect x="342" y="1" width="11" height="11" rx="2.5" fill="{t["peek"]}"/>
    <text x="358" y="10.5" font-size="11.5" fill="{t["muted"]}">PowerToys Peek</text>
  </g>

  <!-- Top Panel: Open Latency -->
  {top}

  <!-- Bottom Panel: Memory Usage -->
  {bot}

  <!-- Footnote -->
  <text x="24" y="{H - 12}" font-size="10.5" fill="{t["muted"]}">Smart mode: 8.3 MB cold idle (1.5 MB private) · warm open on Explorer focus · peak WS memory</text>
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
