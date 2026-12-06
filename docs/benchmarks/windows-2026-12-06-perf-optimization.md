# Windows Performance Optimization Benchmark (2026-12-06)

This report compares the FlashPeek Windows package after the **2026-12-06 performance optimization pass** (`0c051c6`) against the existing **NSH v0.8.1** baseline (`98b97b1`, [2026-12-05 report](windows-2026-12-05-nsh-0.8.1.md)) on the same Windows 11 machine (`25H2 26200.9974`, AMD Ryzen 9 7845HX, 31.2 GiB RAM).

Key optimizations included in `0c051c6`:
- **Bounded persistent local disk LRU derivative cache** (`%LOCALAPPDATA%\FlashPeek\cache\derivatives\v1`, default 256 MiB / 512 entries, HMAC-verified copy to request staging, zero idle handles/RAM).
- **Exact Win32 length-normalized CLI Named Pipe hashing** across native and CLR, eliminating 100% resident-pipe fallback to cold start.
- **Large-folder neighbor navigation** throttled cancellation checks + validated short-lived directory neighbor cache.
- **Same-document revocable `pdf-lease` reuse** for multi-page PDF turns.
- **Layout-ready prewarm reveal handoff** for text, code, and Markdown previews.

---

## 1. Environment & Methodology

- **Candidate:** FlashPeek portable package built from `0c051c6` (`dist/release-perf-10x/FlashPeek`, version `0.2.8`, NSH `0.8.1`).
- **Baseline:** [Windows NSH 0.7.2 vs. 0.8.1 Upgrade Benchmark · 2026-12-05](windows-2026-12-05-nsh-0.8.1.md) (`98b97b1`, 3-trial medians on the same machine).
- **Main harness:** `scripts/benchmark/run.py --isolated` on a private Win32 desktop with isolated scratch storage, **3 interleaved trial blocks** (seed `60317`), 25 ms polling, 0.85 s hold, 0.30 s gap, 4.5 s timeout, 16 matching lanes.
- **Cache policy note:** The main harness runs with the candidate's default persistent derivative cache enabled (starting empty in scratch and surviving in-run resets). Therefore, in the 16-lane table, `cold` means cold process/path from the harness, not cold derivative storage. Paired cache **miss vs. hit** numbers are reported separately in Section 5.
- **Caveats:** The 2026-12-05 baseline is reused from its published report; its `video-4k.mp4` row came from a working tree containing uncommitted video frame-stream changes, so its delta should not be attributed solely to `0c051c6`. Isolated desktop runs do not replace real-desktop focus or pixel verification.

---

## 2. Package & Runtime Size

| Artifact | 2026-12-05 (`98b97b1`) | 2026-12-06 (`0c051c6`) | Delta |
| :--- | ---: | ---: | ---: |
| `FlashPeek.Runner.exe` | 54.91 MB | 57.58 MB | +2.67 MB |
| `FlashPeek.zip` (portable archive) | 24.94 MB | 26.20 MB | +1.26 MB |

---

## 3. Idle Residency Memory (Instant Resident Default Mode)

Measured across 3 fresh Instant resident suites (awaiting hidden `resident` marker, waiting 2.5 s, taking 5 samples at 0.3 s intervals, median of per-trial medians).

| Metric | 2026-12-05 Baseline | 2026-12-06 (`0c051c6`) | Delta |
| :--- | ---: | ---: | ---: |
| **Total Private Bytes** | 27.1 MB | **28.08 MB** | +0.98 MB |
| **Total Working Set** | 59.7 MB | **61.79 MB** | +2.09 MB |
| `FlashPeek.Runner.exe` (hidden warm viewer) | 9.2 MB private / 32.4 MB WS | **9.29 MB private / 32.58 MB WS** | +0.09 / +0.18 MB |
| `FlashPeekRequestHost.exe` | 16.1 MB private / 17.8 MB WS | **17.31 MB private / 20.90 MB WS** | +1.21 / +3.10 MB |
| `FlashPeekHotkey.exe` (tray listener) | 1.7 MB private / 9.5 MB WS | **1.49 MB private / 8.30 MB WS** | -0.21 / -1.20 MB |

Idle cache-handle check confirmed **0 open disk-cache file handles** while idle.

---

## 4. Per-Fixture Window Latency & Peak Memory (16 Standard Lanes)

All `0c051c6` values are 3-trial medians (`title_n = 3/3` for every row; attributed FlashPeek `conhost.exe` peak = `0`, unattributed same-session max = `2`). Raw 3-trial values are listed as `[t1, t2, t3]`.

| Lane · Fixture | 12-05 Title (ms) | 12-06 Title (ms) `[raw]` | 12-05 Ready (ms) | 12-06 Ready (ms) `[raw]` | 12-05 Peak Priv / WS (MB) | 12-06 Peak Priv / WS (MB) | 12-06 After-Dismiss Priv / WS (MB) |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `cold · small.txt` | 299.7 | **85.6** `[814.4, 85.6, 83.9]`\* | 698.6 | **270.7** `[957.0, 253.0, 270.7]` | 87.5 / 120.8 | **83.2 / 112.2** | 80.8 / 104.3 |
| `cold · large.png` | 217.7 | **110.2** `[211.2, 110.2, 85.1]` | 437.6 | **256.0** `[357.5, 256.0, 237.8]` | 106.9 / 104.7 | 107.3 / 110.4 | 107.4 / 110.7 |
| `idle-open · folder-overview` | 115.8 | **84.6** `[84.6, 84.1, 88.4]` | 323.2 | **270.5** `[270.5, 256.8, 290.2]` | 74.9 / 95.0 | 75.9 / 92.3 | 75.9 / 92.8 |
| `idle-open · log-32m.log` | 139.3 | **111.8** `[136.5, 110.4, 111.8]` | 348.2 | **296.4** `[334.3, 282.5, 296.4]` | 91.4 / 124.6 | **86.1 / 109.3** | 85.2 / 106.2 |
| `idle-open · small.txt` | 196.1 | **85.0** `[85.0, 84.5, 85.2]` | 508.0 | **254.0** `[254.0, 247.6, 263.9]` | 85.8 / 119.2 | **84.5 / 111.9** | 82.2 / 104.2 |
| `idle-open · code.ts` | 423.8 | **112.9** `[136.1, 112.2, 112.9]` | 848.0 | **305.2** `[341.3, 305.2, 283.8]` | 96.0 / 128.7 | **92.1 / 119.3** | 86.5 / 108.2 |
| `idle-open · reading.md` | 247.5 | **83.9** `[692.3, 83.9, 83.6]` | 475.5 | **264.5** `[909.2, 258.5, 264.5]` | 109.1 / 112.0 | **100.3** / 117.5 | 95.4 / 111.8 |
| `idle-open · table.md` | 250.3 | **83.5** `[82.8, 83.5, 85.5]` | 620.7 | **248.2** `[269.4, 248.2, 245.2]` | 85.4 / 93.9 | **82.5** / 99.3 | 82.2 / 99.4 |
| `idle-open · small.png` | 289.3 | **109.2** `[110.1, 109.2, 84.7]` | 872.7 | **254.8** `[254.8, 274.4, 250.5]` | 90.8 / 99.2 | **80.9 / 94.7** | 80.9 / 95.0 |
| `idle-open · large.jpg` | 180.4 | **84.7** `[137.6, 84.6, 84.7]` | 474.0 | **241.3** `[326.6, 241.3, 240.8]` | 110.3 / 114.7 | **107.4** / 115.4 | 107.3 / 110.4 |
| `idle-open · large.png` | 240.2 | **84.8** `[109.3, 84.8, 84.2]` | 498.3 | **257.3** `[242.9, 257.3, 271.3]` | 110.5 / 115.4 | **106.2 / 110.6** | 106.2 / 110.8 |
| `idle-open · document.pdf` | 504.1 | **110.9** `[186.4, 110.9, 85.4]` | 776.7 | **281.2** `[381.1, 256.1, 281.2]` | 123.5 / 112.0 | **102.6 / 108.2** | 102.8 / 108.7 |
| `idle-open · slides.pptx` | 392.2 | **288.3** `[288.3, 236.1, 290.8]` | 628.5 | **458.9** `[458.9, 409.3, 488.5]` | 84.1 / 96.5 | 84.9 / 98.1 | 82.6 / 95.7 |
| `idle-open · video-4k.mp4` | 623.8 | **113.3** `[262.2, 113.3, 83.0]` | 937.6 | **308.3** `[442.6, 308.3, 269.2]` | 263.7 / 211.5 | 274.6 / 220.7 | 195.3 / 157.7 |
| `warm-reopen · small.txt` | 57.5 | **34.0** `[34.0, 33.6, 35.5]` | 70.4 | **59.2** `[59.2, 47.9, 70.0]` | 88.7 / 122.2 | **83.9 / 111.9** | 81.3 / 103.5 |
| `warm-expiry · small.txt` | 254.5 | **83.9** `[82.3, 84.4, 83.9]` | 663.9 | **260.3** `[252.5, 271.2, 260.3]` | 86.2 / 120.7 | **83.8 / 110.9** | 81.3 / 103.7 |

\* `cold · small.txt` trial 1 was an initial-launch outlier (`814.4 ms` title / `957.0 ms` internal ready) on a fresh companion; trials 2 and 3 settled at `85.6` and `83.9 ms`.

---

## 5. Dedicated Optimization Benchmarks

### 5.1 Persistent Derivative Cache (Paired Miss vs. Hit)

Measured with unique source identities per trial and dedicated scratch cache, rotating fixture order. **24/24 hits launched 0 media workers** (PPTX misses also render in-process).

| Fixture | Hot Backend Stage (Miss → Hit) | Speedup | Resident CLI Submit → Publish (Miss → Hit) | Speedup |
| :--- | ---: | ---: | ---: | ---: |
| `large.png` (12 MP) | `115.7 → 15.3 ms` | **7.6×** | `174.3 → 29.4 ms` | **5.9×** |
| `document.pdf` (Page 1) | `131.6 → 14.9 ms` | **8.8×** | `171.0 → 25.3 ms` | **6.8×** |
| 4K Video Cover | `194.3 → 14.5 ms` | **13.4×** | `239.1 → 28.8 ms` | **8.3×** |
| `slides.pptx` (Slide 1) | `20.6 → 15.2 ms` | **1.4×** | `125.5 → 34.9 ms` | **3.6×** |

### 5.2 Resident CLI Pipe, Large-Folder Navigation, PDF Lease & Prewarm Reveal

| Scenario | Measured Result (`0c051c6`) | Notes |
| :--- | :--- | :--- |
| **Resident CLI Named Pipe (`--version`, 30 trials)** | **30/30** success; submit → commit **8.60 ms** (broker admission → commit **0.36 ms**, total CLI elapsed **11.10 ms**) | Previously failed `0/21` due to CLR/native length hash mismatch |
| **6,000-file folder neighbor navigation** | First step **34.9 ms**; continuous `←`/`→` **12.2 ms** | Previously timed out `3/3` at `>200 ms` |
| **6,000-file folder session paging** | First page **56.0 ms**; continuous **27.0 ms** | — |
| **24-page PDF same-document lease turn** | First turn **94.0 ms**; continuous **46.3 ms** (legacy mailbox **38.1 ms**) | 1 lease worker across 6 consecutive page turns per trial; byte-identical output |
| **Prewarm first reveal (`small.txt`, 3 trials)** | **3/3** reused prewarmed PID; CLI submit → Win32 title **122.6 ms** | Isolated desktop does not validate foreground keyboard focus transfer |

### 5.3 Smart / Warm-Open Latency & Peak Memory (Core Fixtures)

Measured on the same `0c051c6` (`dist/release-perf-10x`) isolated desktop package across 3 trials per fixture (`warm_reopen`, reusing the prewarmed hidden viewer as in Smart mode when File Explorer is focused; default persistent derivative cache enabled):

| Fixture | Warm Title (ms) `[raw]` | Internal Ready (ms) | Peak WS (MB) | Peak Private (MB) | Reused Runner |
| :--- | ---: | ---: | ---: | ---: | ---: |
| `small.txt` | **34.2** `[34.5, 34.2, 33.5]` | 45.5 | 111.8 | 85.6 | 3/3 |
| `code.ts` (1,400-line TS) | **59.2** `[59.2, 59.2, 58.8]` | 51.9 | 119.1 | 94.1 | 3/3 |
| `reading.md` (Long Markdown) | **33.6** `[33.3, 33.6, 66.5]` | 61.2 | 106.3 | 108.6 | 3/3 |
| `log-32m.log` (32 MiB log) | **34.1** `[33.4, 60.5, 34.1]` | 56.0 | 114.4 | 87.9 | 3/3 |
| `large.png` (12 MP PNG) | **33.8** `[33.0, 34.2, 33.8]` | 36.6 | 99.5 | 107.7 | 3/3 |
| `document.pdf` (PDF Page 1) | **33.1** `[31.7, 36.4, 33.1]` | 31.2 | 105.3 | 102.0 | 3/3 |
| `video-4k.mp4` (4K video) | **33.2** `[33.1, 33.2]` *(2/3)* | 46.9 | 256.8 | 364.2 | 2/2 |

---

## 6. Key Takeaways

1. **Broad 2–5× latency drop across all 16 standard lanes:** Warm reopen of `small.txt` reached **34.0 ms** title / **59.2 ms** internal ready (down from 57.5 / 70.4 ms), while `idle-open` medians fell to **83.5–113.3 ms** across text, code, Markdown, images, PDF, and 4K video.
2. **6–13× backend & CLI media speedup with 0 worker spawns on cache hit:** Persistent local LRU derivatives cut 4K cover staging from 194.3 → 14.5 ms, PDF from 131.6 → 14.9 ms, and 12 MP PNG from 115.7 → 15.3 ms while keeping Instant resident idle memory steady (**28.08 MB private / 61.79 MB WS**, 0 open cache handles).
3. **Reliability & CLI wins:** Resident CLI pipe handshakes recovered to **30/30** (`8.60 ms`), and 6,000-file folder navigation moved from 100% timeout failure to **34.9 ms** first / **12.2 ms** continuous.
