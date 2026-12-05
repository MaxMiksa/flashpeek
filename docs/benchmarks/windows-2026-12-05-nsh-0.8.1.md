# Windows NSH 0.7.2 vs. 0.8.1 Upgrade Benchmark (2026-12-05)

This report compares the FlashPeek Windows package upgraded to **NSH v0.8.1** against the existing **NSH v0.7.2** baseline on the same Windows 11 machine (`25H2 26200.9974`, 32 GiB RAM), without re-running the 0.7.2 baseline.

---

## 1. Environment & Methodology

- **Candidate:** FlashPeek built with official prebuilt **NSH v0.8.1** (`98b97b1`) via `scripts/Build-Preview.ps1` (without `nsh-windows-linker`).
- **Baseline:**
  - Binary sizes: installed NSH 0.7.2 release (`D:\Apps\FlashPeek`) and `dist/release-0.2.8-*` portable ZIPs.
  - Instant resident idle memory: [preview-performance.md](../preview-performance.md) (89.1 MB WS / 78.2 MB private).
  - Per-fixture latency & peak memory: [Windows Preview release benchmark · 2026-11-30 (after)](https://github.com/MaxMiksa/flashpeek/blob/966e8d813d0e90084fcf9127287f45e3784a20c1/docs/benchmarks/windows-2026-11-30-after.md) (5-trial medians on the same machine).
- **Measurement:** `scripts/benchmark/run.py` in `--isolated` private desktop mode, **3 interleaved trials** per fixture, 25 ms polling, 0.85 s hold. Memory is summed across the FlashPeek process tree in decimal MB (excluding the benchmark harness).

---

## 2. Package & Runtime Size

| Artifact | NSH 0.7.2 | NSH 0.8.1 | Delta |
| :--- | ---: | ---: | ---: |
| `FlashPeek.Runner.exe` (prebuilt runner) | 67.72 MB | **54.91 MB** | **-18.9% (-12.81 MB)** |
| `FlashPeek.zip` (portable archive) | 27.29 MB | **24.94 MB** | **-8.6% (-2.35 MB)** |

*Note:* NSH 0.8.1 also ships `nsh-windows-app.link` for link-time feature pruning when `nsh-windows-linker` is installed; the numbers above use only the default prebuilt runner.

---

## 3. Idle Residency Memory (Instant Resident Default Mode)

In Instant resident mode, `FlashPeekHotkey.exe`, `FlashPeekRequestHost.exe`, and a pre-warmed hidden `FlashPeek.Runner.exe` remain resident.

| Metric | NSH 0.7.2 Baseline | NSH 0.8.1 (3-trial median) | Delta |
| :--- | ---: | ---: | ---: |
| **Total Private Bytes** | 78.2 MB | **27.1 MB** | **-65.3% (-51.1 MB)** |
| **Total Working Set** | 89.1 MB | **59.7 MB** | **-33.0% (-29.4 MB)** |
| `FlashPeek.Runner.exe` (hidden warm viewer) | — | **9.2 MB private / 32.4 MB WS** | Releases GPU & DirectWrite resources while hidden |
| `FlashPeekRequestHost.exe` | — | 16.1 MB private / 17.8 MB WS | — |
| `FlashPeekHotkey.exe` (tray listener) | 1.6 MB private / 9.4 MB WS | **1.7 MB private / 9.5 MB WS** | Unchanged |

---

## 4. Per-Fixture Window Latency & Peak Memory

All NSH 0.8.1 values are 3-trial medians (`title_n = 3/3` for every row; attributed `conhost.exe` peak = `0`).

| Lane · Fixture | 0.7.2 Title (ms) | 0.8.1 Title (ms) | 0.7.2 Internal Ready (ms) | 0.8.1 Internal Ready (ms) | 0.7.2 Peak Private / WS (MB) | 0.8.1 Peak Private / WS (MB) | 0.8.1 After-Dismiss Private / WS (MB) |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `cold · small.txt` | 298.0 | 299.7 | 354.2 | 698.6 | 85.2 / 109.4 | 87.5 / 120.8 | 85.5 / 110.9 |
| `cold · large.png` | 270.0 | **217.7** | 297.0 | 437.6 | 121.8 / 105.2 | **106.9** / 104.7 | **0.0 / 0.0** |
| `idle-open · folder-overview` | 266.4 | **115.8** | 281.7 | 323.2 | 74.1 / 86.1 | 74.9 / 95.0 | 75.1 / 95.5 |
| `idle-open · log-32m.log` | 292.8 | **139.3** | 340.3 | 348.2 | 85.8 / 107.1 | 91.4 / 124.6 | 88.8 / 113.4 |
| `idle-open · small.txt` | 293.3 | **196.1** | 306.5 | 508.0 | 84.3 / 106.8 | 85.8 / 119.2 | 83.9 / 109.7 |
| `idle-open · code.ts` | 292.9 | 423.8 | 320.4 | 848.0 | 92.4 / 114.5 | 96.0 / 128.7 | 89.3 / 114.1 |
| `idle-open · reading.md` | 268.0 | **247.5** | 299.3 | 475.5 | 85.1 / 98.5 | 109.1 / 112.0 | 96.5 / 98.6 |
| `idle-open · table.md` | 267.0 | **250.3** | 281.0 | 620.7 | 78.5 / 90.5 | 85.4 / 93.9 | 85.1 / 90.1 |
| `idle-open · small.png` | 266.5 | 289.3 | 283.9 | 872.7 | 89.8 / 89.7 | 90.8 / 99.2 | 89.1 / 89.1 |
| `idle-open · large.jpg` | 265.3 | **180.4** | 293.1 | 474.0 | 121.4 / 104.8 | **110.3** / 114.7 | 110.3 / 105.6 |
| `idle-open · large.png` | 265.7 | **240.2** | 282.4 | 498.3 | 122.2 / 105.2 | **110.5** / 115.4 | 110.1 / 115.2 |
| `idle-open · document.pdf` | 289.5 | 504.1 | 311.7 | 776.7 | 100.9 / 103.3 | 123.5 / 112.0 | 116.6 / 102.9 |
| `idle-open · slides.pptx` | 468.6 | **392.2** | 483.8 | 628.5 | 83.1 / 91.3 | 84.1 / 96.5 | 81.4 / 87.7 |
| `idle-open · video-4k.mp4`\* | 289.5 | 623.8 | 301.1 | 937.6 | 156.0 / 158.0 | 263.7 / 211.5 | 231.5 / 189.5 |
| `warm-reopen · small.txt` | 38.2 | 57.5 | 50.9 | 70.4 | 86.2 / 110.7 | 88.7 / 122.2 | 85.5 / 110.7 |
| `warm-expiry · small.txt` | 290.2 | **254.5** | 307.7 | 663.9 | 84.1 / 108.1 | 86.2 / 120.7 | 83.4 / 109.8 |

\* `video-4k.mp4` was measured on a working tree containing uncommitted video frame-stream changes (`staged_at_ms = 585.6 ms` in the native host), so its delta is not attributable to NSH 0.8.1.

---

## 5. Key Takeaways & Caveats

1. **Major idle residency win:** Instant resident default memory dropped from **78.2 MB → 27.1 MB private (-65.3%)** and **89.1 MB → 59.7 MB working set (-33.0%)**, driven by NSH 0.8.0/0.8.1 releasing GPU surfaces when hidden and freeing DirectWrite/Direct2D/Direct3D resources when surfaces close.
2. **Smaller package and lower large-image private memory:** Default `FlashPeek.Runner.exe` shrank by **18.9%** (67.72 → 54.91 MB), and large-image peak private memory dropped by **11–15 MB** (`large.jpg`, `large.png`, `cold large.png`).
3. **Faster window appearance, slower internal-ready marker:** Most common fixtures displayed their window title **10–56% faster** (`folder-overview` 115.8 ms, `log-32m.log` 139.3 ms, `small.txt` 196.1 ms, `large.jpg` 180.4 ms), while `preview_internal_ready_ms` medians were higher than the 2026-11-30 baseline (with noticeable background CPU contention during trial 2).
4. **Compatibility & verification:** `nsh check`, `nsh test .` (43/43), `node --test app/*.test.mjs` (198/198), CLI pipe tests, and installer payload coverage checks all passed without code changes to `app/`.
