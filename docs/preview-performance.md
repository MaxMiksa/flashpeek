# Preview performance on Windows

Preview bounds both the source reads and the work needed to display them. File Explorer, CLI, and external hosts use the same viewer and media helper; none of them prefetches neighboring files.

## Loading strategy

- **Text:** Read a source prefix of at most 160 KiB, 4,000 lines and 8,192 UTF-16 units per line. Drop highlighting above a separate budget (64 Ki UTF-16 units, 1,500 lines or a line over 2,048 units), without changing write-back eligibility. Large Markdown is parsed as a whole so references and footnotes still resolve, then drawn near the viewport; an individual oversized table, list, code block or footnote degrades locally to a scrollable plain-text block instead of flattening the whole document. Size and line gates are also used in [QuickLook](https://github.com/QL-Win/QuickLook/blob/fb862ee7080ad9f2dc6ade4354105cc3859544e2/QuickLook.Plugin/QuickLook.Plugin.TextViewer/TextViewerPanel.cs#L331-L405) and [VS Code](https://github.com/microsoft/vscode/blob/aa8b6108589ac94b357e919d633f885c0fb12375/src/vs/editor/common/model/textModel.ts#L337-L348).
- **Images and PDFs:** Stage small static JPEG/PNG (including EXIF Orientation=1 JPEGs) directly. A short-lived helper stages a bounded copy of larger allowed images (JPEG up to 50 MP, PNG/WebP/BMP/first-frame GIF/ICO/TIFF up to 12 MP, PDF page 1 up to 50 MP DIPs) within 2,048 pixels on either side and 3 megapixels, preserving orientation and transparency through a unified transform pipeline. Opaque derivatives prefer JPEG and transparent PNGs use fast non-adaptive filtering (`WICPngFilterNone`). Animated images show a validated static first frame before enabling animation, and camera RAW prefers explicit embedded previews before scanning fallback regions. Multi-page PDFs render thumbnails natively at target thumbnail size (`<= 176×208`) on a lower-priority channel so main page navigation immediately preempts background thumbnails, with short-lived active-document handle reuse and off-screen lease release. The viewer tracks categorized memory estimates across static images, PDF pages/thumbnails, Office assets, and nested media, skipping warm standby on close when heavy-media pressure is high while still recycling before runaway sessions grow unbounded.
- **Folders, Office & Cross-volume Media:** Large folders deliver a bounded first screen immediately without blocking on full sorting or pre-writing continuation pages, then serve sorted pages and statistics on demand via the host session. Office documents deliver the first slide (PPTX), first visible sheet window (XLSX), or first text/image section (DOCX) upfront and fetch subsequent parts on demand (in-page search covers currently loaded segments). Cross-volume playable videos present a validated cover frame immediately while the controlled playback copy completes length, identity, and SHA-256 verification in the background before unlocking playback. Small editable text files stay on the direct fast path without extra session handshakes.
- **Rapid switching:** Keep only the newest waiting read. Cancel superseded media work immediately, write a `cancelled` marker for superseded pre-launched requests so the viewer does not spin-wait, publish only the current selection, and use filesystem replies instead of polling on the critical path. When a recycle is required, the exiting runner writes its PID into `recycle` and hosts wait for process exit confirmation rather than relying on a fixed 160 ms sleep. Like [PowerToys Peek](https://github.com/microsoft/PowerToys/blob/abe9f4ebc6535ea71cf13c20c3ffba59f1505530/src/modules/peek/Peek.FilePreviewer/FilePreview.xaml.cs#L235-L268), stale work is dropped rather than queued for completion. An unsaved editor still blocks replacement.
- **Audio & Video:** Local audio and video playback (up to 128 MiB) uses direct reads where possible or bounded staged copies with timeout protection. When video exceeds playback limits or uses an unsupported codec, Preview falls back to extracting a single static JPEG poster frame via [Windows Media Foundation](https://learn.microsoft.com/en-us/windows/win32/medfound/mf-source-reader-enable-video-processing) (respecting rotation metadata) before falling back to a status card.
- **First open and idle (dual residency mode):** Preview supports two tray-switchable modes:
  - **Instant resident (default):** Keeps the request host and a silently pre-warmed hidden viewer ready (without flashing or stealing focus), delivering directly to the warm window (~38–42 ms for text, 32 MiB logs, and folders; ~34–66 ms for long Markdown; initial idle **89.1 MB WS / 78.2 MB private** with bounded 4 MiB decode / 2 MiB encode caches in the custom resident runner). Closing hides the window and unmounts the previous preview; after heavy browsing, if the hidden viewer stays idle (~2.1 s) above 110 MB private memory, it silently replaces itself in the background back down to **~100.7 MB WS / 80.9 MB private** without flashing or interrupting incoming requests. Text services are activated once on first real display and reused across previews to avoid ~2 s RichEdit cold-start spikes (42-run core stress max **102.7 ms**).
  - **Low-memory mode:** Only the native keyboard listener stays resident (**9.4 MB WS / 1.6 MB private**, under 10 MB on both measures). Idle hosts exit immediately and the viewer exits after 2.5 s of standby. Switching from Instant resident to Low-memory keeps any visible preview open and gracefully releases idle resident processes.
- **Preview window:** The window is sized before it is shown, from a bounded sample of staged lines. Markdown sizing accounts for heading spacing, list indentation and the outline control; plain text and code use source line height and the appropriate gutter. If Windows still reports the hidden window's geometry when the outline opens, the animation starts from the document-sized frame instead. Documents that exceed 75% of the display's work area still scroll. Sizing does not parse or allocate a second document. The hidden top bar does not keep its blur or metadata views mounted; pinning it disables the extra pointer tracking.

## Local measurements

On one Windows machine, both builds used the official NSH 0.7.2 runner. The test Markdown contained 980 heading/paragraph pairs, within the host's text and line limits. Latency was measured from launching the executable with an already staged request to the ready marker, not from pressing Space in the host. Fresh-process values are medians of five interleaved runs; the reuse numbers are an example from one sequence.

- **Fresh process, long Markdown:** 393 → 312 ms to ready; 161 → 79 MiB of private memory after rendering; sampled peak 161 → 86 MiB.
- **Long Markdown in an existing process:** 203 → 111 ms to ready. After switching back to small text, private memory was 129 → 83 MiB.
- **Fresh process, small text:** about 79 MiB with either build; no consistent speed improvement. A separately built, smaller NSH runner did not materially improve startup in this test, so the official prebuilt runner remains in use.

### Heavy blocks and media

Three interleaved runs per synthetic fixture on Windows, from Explorer-host staging through the real isolated runner's `ready` marker. These are medians, not first-run or P95 results. Private memory is for the viewer after render; the image worker has already exited and its transient memory is not included.

- **Markdown with one 600-row table:** 598 → 376 ms; 184 → 87 MiB. The new viewer shows plain text for this fixture instead of formatting all 600 rows.
- **12-megapixel JPEG:** 438 → 436 ms; 92 → 84 MiB. The helper staged a 2,000 × 1,500 image.
- **12-megapixel transparent PNG:** 375 → 453 ms; 93 → 84 MiB. Resizing trades some initial latency for lower retained memory.
- **Three successive 12-megapixel JPEGs:** At the third `ready` marker, viewer private memory was 121 → 72 MiB in one run; the new viewer recycled before loading the third distinct image.
- **Rapid switching:** In a reuse run with 13 requests, the last became ready in 44 ms after dispatch; only one intermediate request reached `ready`. This is an example, not keyboard-to-paint timing.

First use of a fresh executable can be much slower. The NSH runtime still sets the baseline for small files, and very large videos or videos requiring too much read-ahead may not produce a poster.

### Lightweight listener and first open

On the same Windows machine, the old idle listener used about **12.2 MiB private bytes / 18.6 MiB working set**. The standalone native candidate used **1.2 MiB / 6.7 MiB**, respectively, under 10,000,000 bytes on both measures. Neither the viewer nor the selection host was resident during that idle measurement.

With a warm filesystem cache and a fresh isolated viewer each time, three interleaved host runs per fixture gave these median dispatch-to-`ready` times:

- Small text: **290 → 273 ms**.
- 12-megapixel transparent PNG: **1,146 → 1,141 ms** (effectively unchanged).
- 4K H.264 poster: **1,034 → 949 ms**.

These results exclude physical key delivery and the desktop compositor, and are not a first-open-after-sign-in or tail-latency measurement. The resident memory savings were substantial; first-open latency improved modestly for some files and varied across runs.

For the latest release measurements covering parallel 4K poster launch (289.5 ms title / 339–377 ms first painted frame), zero `conhost.exe` overhead, 38.2 ms warm-standby reopen (auto-exiting to 0 viewer processes after 2.5 s idle), 32 MiB log first screen (292.8 ms), 41.2 ms cross-volume 64 MiB WAV staging, and tray residency (9.4 MB working set / 1.6 MB private), see [Windows Preview release benchmark · 2026-11-30 (after)](benchmarks/windows-2026-11-30-after.md).

For the four-step progressive loading architecture benchmark (6,000-entry folder first screen 381.9 → 277.1 ms, PPTX first screen 511.0 → 329.3 ms, 24-page PDF peak private memory 202.5 → 172.1 MB, heavy-to-light close recovery 2,634.1 → 152.3 ms, and warm reopen 45.7 ms), see [Windows Preview loading architecture benchmark · 2026-11-30](benchmarks/windows-2026-11-30-loading-arch.md).
