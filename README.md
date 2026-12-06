<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/icons/preview-dark.svg">
    <img src="assets/icons/preview-light.svg" alt="FlashPeek Logo" width="64" height="64">
  </picture>
</p>

<h1 align="center">FlashPeek</h1>

<p align="center">
  <strong>Press <code>Space</code> to preview any file on Windows in milliseconds — ultra-low memory, zero-dependency formats, and real-time in-place editing.</strong>
</p>

<p align="center">
  <a href="https://github.com/MaxMiksa/flashpeek/releases/latest"><img alt="Latest Release" src="https://img.shields.io/github/v/release/MaxMiksa/flashpeek?label=Release&amp;color=2563eb&amp;logo=github&amp;logoColor=white" /></a>
  <img alt="Platform" src="https://img.shields.io/badge/Windows-10%20%7C%2011%20x64-0ea5e9" />
  <a href="LICENSE"><img alt="License" src="https://img.shields.io/badge/License-MIT-10b981" /></a>
  &nbsp;
  <a href="README.zh-CN.md"><img alt="简体中文" src="https://img.shields.io/badge/%E7%AE%80%E4%BD%93%E4%B8%AD%E6%96%87-1f2937" /></a>
</p>

<p align="center">
  Select any file or folder in File Explorer or on the desktop and press <strong>Space</strong>, run <code>flashpeek &lt;path&gt;</code> from your terminal, or integrate any app via the standard <a href="docs/host-protocol.md">host protocol</a>.
</p>

<p align="center">
  <a href="assets/videos/flashpeek-promo.mp4">
    <img src="assets/videos/flashpeek-promo-poster.jpg" alt="Watch the 66s FlashPeek product film" width="780" />
  </a>
  <br />
  <sub>▶ <a href="assets/videos/flashpeek-promo.mp4">Watch the 66s Product Film</a> (1080p · 20 fps · 9.0 MB) · Music: "Chill Wave" by Kevin MacLeod (CC BY 4.0)</sub>
</p>

---

## Why FlashPeek

| Pillar | What Makes It Different |
| :--- | :--- |
| **One-Key Instant Launch** | Press **`Space`** on any file or folder in File Explorer or on the desktop — or invoke the exact same viewer from CLI (`flashpeek`) and external apps via the [host protocol](docs/host-protocol.md). |
| **34 ms Speed** | Reopens small text in **34 ms**, and opens text, code, long Markdown, 12 MP PNGs, PDFs, and 4K video in **84–113 ms** (`idle-open`, 2026-12-06 benchmark). A bounded local derivative cache delivers **6–13×** repeat media speedups with zero extra worker spawns, 6,000-file folder stepping runs in **12.2 ms**, and resident CLI calls complete in **8.6 ms**. |
| **8.3 MB Ultra-Low Memory** | **Smart / Low-memory mode** idles at just **8.3 MB WS / 1.5 MB private** in the background and prewarms automatically when File Explorer takes focus. Even default **Instant resident** mode idles at **28.1 MB private / 61.8 MB WS** on NSH 0.8.1 with **0 open cache handles**. |
| **All Formats, Zero Dependencies** | Built-in rendering for Markdown (offline LaTeX & Mermaid), code, CSV/TSV, Office (`.docx`/`.xlsx`/`.pptx`), PDF, SQLite, Jupyter Notebooks, images/RAW/SVG/fonts, audio/video, folders, and archives — **no Office, WPS, or plugin packs required**. |
| **Real-Time In-Place Editing** | Press **`Ctrl+E`** or click editable text to fix typos, notes, or configs on the spot without launching a heavy editor — with syntax-checked **autosave**, **`Ctrl+S`** manual save for code, and on-disk conflict protection. |

<p align="center">
  <img src="assets/screenshots/hero-markdown.png" alt="FlashPeek rendering Markdown with tables, Mermaid flowchart, and LaTeX math" width="780" />
</p>

---

## Quick Start

### One-line install (PowerShell)

```powershell
irm https://raw.githubusercontent.com/MaxMiksa/flashpeek/main/install.ps1 | iex
```

Verifies SHA-256 against the latest GitHub Release, installs FlashPeek for your user account, adds `flashpeek` to `PATH` (including the current shell), and starts global **Space** preview.

<details>
<summary>CMD one-liner &amp; custom install options</summary>

- **Command Prompt (CMD)**:
  ```cmd
  powershell -NoProfile -ExecutionPolicy Bypass -Command "irm https://raw.githubusercontent.com/MaxMiksa/flashpeek/main/install.ps1 | iex"
  ```
- **Custom options** (via environment variables before `irm ... | iex`, or parameters on a downloaded `install.ps1`):
  - `FLASHPEEK_VERSION` / `-Version` — install a specific version (e.g. `0.2.8`)
  - `FLASHPEEK_INSTALL_DIR` / `-InstallDir` — choose a custom folder
  - `FLASHPEEK_NO_HOTKEY=1` / `-NoHotkey` — skip global Space preview &amp; sign-in startup
  - `FLASHPEEK_NO_PATH=1` / `-NoPath` — do not modify `PATH`

</details>

### Manual download

Or download the latest build from [**GitHub Releases**](https://github.com/MaxMiksa/flashpeek/releases/latest):

| Package | Best for | Notes |
| :--- | :--- | :--- |
| **Installer (`FlashPeek-Setup.exe`)** | Daily Windows use *(Recommended)* | Optional sign-in startup, `PATH` integration for CLI, and background update checks |
| **Portable (`FlashPeek.zip`)** | Zero-install / USB / manual control | Extract anywhere and run directly; manual updates |

### Basic workflow

1. Launch `FlashPeekHotkey.exe` to enable global **Space** preview (a lightweight tray icon appears).
2. Select a local file or folder in File Explorer or on the desktop and press **`Space`**.
3. Press **`Esc`** (or **`Space`** when not editing) to close, **`←` / `→`** to step through neighboring files, or **`Ctrl+E`** to edit Markdown.

To keep the current page for comparison, click a file in a folder preview or follow a Markdown file link within the document's directory tree. The target opens in a separate preview window; web links still open in the browser.

**Have a path instead?** Copy the full path of one local file or folder from any app and press **`Ctrl+Alt+Shift+P`** to preview it. Explorer’s “Copy as path” quotes are supported. If the shortcut is taken, choose **Preview copied path** from the tray menu. FlashPeek reads the clipboard only on request and leaves it unchanged.

Select multiple local files in File Explorer and press **`Space`** to start at the focused file. Use **`←` / `→`** or the top-bar buttons to cycle through the selected files in view order. Use **`Alt+←` / `Alt+→`** when arrows page or seek within the preview, and save any edits before switching.

> If Space conflicts with another tool, use the FlashPeek tray menu to choose a shortcut such as F8, pause or resume the listener, or reset to Space. File dialogs, search boxes, and rename fields do not trigger previews.

<details>
<summary>Keyboard shortcuts, tray options &amp; updates</summary>

| Shortcut | Action |
| :--- | :--- |
| `Space` / `Esc` | Open or close preview |
| `←` / `→` or `Alt+←` / `Alt+→` | Cycle within the selection, or step through neighboring files for a single item |
| `Ctrl+E` | Toggle Markdown Preview / Edit mode |
| `Ctrl+F` | In-page search (text, Markdown, Office, folders, archives) |
| `Alt+Enter` | Toggle full screen (also available beside Close) |
| `Ctrl+` `+` / `-` / `0` | Zoom in / out / reset without resizing the window |
| `Ctrl+Shift+O` | Open or locate the original file |
| `Ctrl+Shift+T` | Pin window always on top (new previews open side-by-side) |
| `Ctrl+Shift+H` | Pin or auto-hide the top bar |
| `Ctrl+C` | Copy current image or video frame (`Ctrl+Shift+C` for PDF page text) |

- **Tray menu**: Choose *Instant resident*, *Low-memory*, or *Smart mode*. Smart switches back to Low-memory after File Explorer leaves the foreground for 5 seconds; this never closes an open preview. The tray also manages sign-in startup, opt-in font preview, and updates (installed builds). Use `FlashPeekHotkey.exe --enable | --disable | --status | --stop` to control the listener from PowerShell.
- **Updates**: Installed builds check in the background and verify SHA-256 via `FlashPeekUpdater.exe --check` / `--update`. Portable builds update by stopping `FlashPeekHotkey.exe --stop` and replacing the folder.

</details>

---

## Supported Formats

| Category | Built-in Capabilities |
| :--- | :--- |
| **Markdown, Tables & Code** | Rendered Markdown (offline LaTeX math, Mermaid diagrams, collapsible outline), CSV/TSV aligned tables, UTF-8 / UTF-16 / GBK / GB18030 text (Head/Tail & chunked paging for > 160 KiB files), syntax-highlighted source code |
| **Office (Read-only)** | `.docx`, `.xlsx` (multi-sheet, styles, merged cells), `.pptx` (slide outline) with zero Office/WPS dependency; bounded text extraction for legacy `.doc` / `.xls` / `.ppt` |
| **SQLite (Read-only)** | Browse tables in `.sqlite`, `.sqlite3`, and SQLite `.db` files; up to 200 rows and 16 columns per table, with BLOB sizes instead of contents |
| **Jupyter Notebooks (Read-only)** | Browse Markdown, code, and saved outputs in v4 `.ipynb` files without executing cells |
| **PDF** | On-demand multi-page rendering, zoom, page jump, collapsible thumbnail sidebar, and per-page selectable text extraction |
| **Images, Vector & Fonts** | JPEG (up to 50 MP), PNG, WebP, BMP, GIF, ICO, TIFF, SVG, WIC HEIC/AVIF, RAW thumbnails with zoom, pan, 90° rotation, and `Ctrl+C` copy; opt-in `.ttf` / `.otf` font preview |
| **Audio & Video** | Local playback (with on-demand Range streaming) for MP3, WAV, M4A, FLAC, OGG, AAC, WMA and MP4, M4V, MOV, WebM, MKV — featuring **50.6 ms / 97.9 ms** (360p / 4K) frame stepping (`,` / `.`), zero-backjump resume, frame copy, seek, and volume controls |
| **Folders & Archives** | Progressive paginated folder overview; read-only inspection for `.zip` (OEM/GBK & UTF-8), `.rar`, `.7z`, `.tar`/`.gz`/`.bz2`/`.xz` with bounded single-entry & nested preview without full extraction |

Unsupported, cloud-only, locked, or oversized files show a clean status card explaining why, with one-click **Open** and **Locate** actions.

SQLite preview uses Windows' built-in SQLite engine. Close the writing app and checkpoint or export a standalone copy if the database still needs its journal or WAL sidecars; FlashPeek never recovers or modifies it.

**Jupyter Notebooks (`.ipynb`, v4)** open read-only. Read Markdown, code with its language and execution count, and saved text, stream, PNG/JPEG or error output. No kernel starts and no HTML, scripts or external images are loaded. The reader accepts files up to 4 MiB and shows at most 200 cells; it reports clipped or omitted content.

<p align="center">
  <img src="assets/screenshots/preview-office.png" alt="Zero-dependency multi-sheet Excel preview" width="760" />
</p>

<p align="center">
  <img src="assets/screenshots/preview-archive.png" alt="Built-in ZIP archive catalog preview" width="760" />
</p>

---

## Inline Editing & Safety

Editable UTF-8 files up to 160 KiB can be edited directly across all entry points (unless `--read-only` is passed). Explorer and CLI automatically reload clean previews, including read-only ones, when the source changes; external hosts can opt into change notifications. If a file changes on disk while you edit, FlashPeek protects your draft and lets you copy or reload instead of overwriting.

- **Markdown reading position** — Switching between Preview and Edit keeps you near the same passage, so you don't have to scroll back to it.
- **Autosave** — Markdown, plain text, notes, CSV/TSV, and structured configs (`.json`, `.yaml`, `.toml`, `.ini`, etc.). Invalid config syntax is never written to disk.
- **`Ctrl+S` manual save** — Common source code files (`.ts`, `.js`, `.py`, `.rs`, `.go`, `.cs`, `.cpp`, `.ps1`, etc.). Closing never saves an uncommitted draft automatically.
- **Read-only** — Binary/Office/archive files, non-UTF-8 files, actual `.env` files, truncated views, mixed line endings, and hard-linked/redirected files display a clear reason banner.

<p align="center">
  <img src="assets/screenshots/preview-code.png" alt="Syntax-highlighted TypeScript code preview" width="760" />
</p>

<details>
<summary>Full editable extension rules</summary>

- **Autosave**: `.md`, `.markdown`, `.txt`, `.text`, `.rst`, `.adoc`, `.org`, `.log`, `.csv`, `.tsv`, `README`, `LICENSE`, `.json`, `.jsonc`, `.yaml`, `.yml`, `.toml`, `.ini`, `.gitignore`, `.gitattributes`, `.env.example`.
- **`Ctrl+S` only**: `.js`, `.ts`, `.tsx`, `.jsx`, `.py`, `.sh`, `.ps1`, `.html`, `.css`, `.scss`, `.less`, `.xml`, `.sql`, `.rs`, `.go`, `.java`, `.cs`, `.cpp`, `.c`, `.h`, `.hpp`, `.bat`, `.cmd`, `.vue`, `.svelte`, `Dockerfile`, `Makefile`.

See [docs/text-autosave.md](docs/text-autosave.md) for save-safety rules and memory measurements.

</details>

---

## Performance & Comparison

Measured on the same Windows 11 machine against QuickLook 4.5.0, PowerToys Peek 0.97.2, and WinQuickLook 3.11.11:

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/charts/benchmark-comparison-dark.svg">
    <source media="(prefers-color-scheme: light)" srcset="assets/charts/benchmark-comparison-light.svg">
    <img src="assets/charts/benchmark-comparison-light.svg" alt="Windows 11 benchmark comparison: FlashPeek vs QuickLook vs PowerToys Peek vs WinQuickLook" width="100%">
  </picture>
</p>

| Metric / Capability | FlashPeek v0.2.8 | QuickLook 4.5.0 | PowerToys Peek 0.97.2 | WinQuickLook 3.11.11 |
| :--- | :--- | :--- | :--- | :--- |
| **Idle memory** | **28.1 MB private / 61.8 MB WS** *(Low-mem / Smart: **8.3 MB WS / 1.5 MB priv**)* | 115.9 MB | 104.7 MB (+ host) | 129.8 MB |
| **Small text open** | **34 ms** *(warm)* / **85 ms** *(idle)* | 475 ms | 876 ms | —* |
| **1,400-line TS open / memory** | **113 ms / 119 MB** *(92 MB priv)* | 471 ms / 428 MB | 851 ms / 572 MB | 88 ms / 212 MB |
| **Long Markdown open / memory** | **84 ms / 118 MB** *(100 MB priv)* | 496 ms / 690 MB | 853 ms / 413 MB | 85 ms / 415 MB |
| **12 MP PNG open / memory** | **85 ms / 111 MB** *(106 MB priv)* | 453 ms / 517 MB | 850 ms / 308 MB | 132 ms / 477 MB |
| **32 MiB log open / memory** | **112 ms / 109 MB** *(Head/Tail)* | 880 ms / 504 MB | 849 ms / 848 MB | 564 ms / 497 MB |
| **PDF first page** | **111 ms** *(108 MB WS)* | 648 ms | 853 ms | —* |
| **4K video open / memory** | **113 ms / 221 MB** | 546 ms / 1,202 MB | 876 ms / 516 MB | 113 ms / 686 MB |
| **Direct editing & save** | **Yes** *(autosave + `Ctrl+S`)* | No | No | No |
| **Office & Archives** | **Built-in, zero dependency** | Plugins / handlers | System handlers / none | System handlers / none |
| **Entry points** | Explorer, CLI, Host Protocol | Explorer + file managers | Explorer (`Ctrl/Shift+Space`) | Explorer |

> **2026-12-06 optimization highlights:** Persistent derivative cache hits accelerate 12 MP PNG / PDF / 4K cover staging by **7.6×–13.4×** (0 media worker spawns), 6,000-file folder stepping runs in **34.9 ms** first / **12.2 ms** continuous, resident CLI pipe calls commit in **8.6 ms** (30/30), and video frame stepping drops by **71–74%** (50.6 ms 360p / 97.9 ms 4K).

<sub>FlashPeek v0.2.8 numbers are 3-trial medians on NSH 0.8.1 with the default persistent derivative cache enabled; memory figures match the chart above (peak Working Set). *WinQuickLook was tested from an unpackaged source build where some formats hit a file-association icon error before rendering. Full methodology, raw numbers, and feature matrix: <a href="docs/benchmarks/windows-2026-12-06-perf-optimization.md">2026-12-06 Optimization Benchmark</a>, <a href="docs/benchmarks/windows-2026-12-05-nsh-0.8.1.md">NSH 0.8.1 Benchmark</a>, <a href="docs/benchmarks/windows-2026-12-05-video-session.md">Video Session Benchmark</a>, <a href="docs/competitor-comparison.md">Competitor Comparison</a>, <a href="docs/preview-performance.md">Performance Strategy</a>, and <a href="docs/windows-preview-benchmark.md">Windows Benchmark</a>.</sub>

---

## CLI & External App Integration

With the FlashPeek folder on your `PATH`, invoke `flashpeek` from PowerShell, Command Prompt, scripts, or AI assistants:

```powershell
flashpeek README.md                  # Preview (editable if supported)
flashpeek .\docs --read-only         # Force read-only preview
flashpeek .\report.pdf --wait        # Wait until the preview window closes
flashpeek .\a.png --new-window       # Open side-by-side in a new window
flashpeek --close                    # Dismiss the active preview window
```

Options: `--read-only` · `--new-window` · `--wait` · `--lang <zh|en>` · `--close` · `--help` · `--version`

Any third-party desktop application can integrate with FlashPeek using either the CLI or the standard [**Host Protocol**](docs/host-protocol.md), without requiring `FlashPeekHotkey.exe`.

---

## Build from Source & License

Building from source requires [NSH 0.8.1 for Windows x64](https://github.com/longbridge/nsh/releases/tag/v0.8.1) and Visual Studio C++ x64 Build Tools (no local Rust toolchain required for standard builds). See [**docs/development.md**](docs/development.md) for build, test, and dataset generation instructions.

FlashPeek is released under the [MIT License](LICENSE). Distributions include notices for NSH's prebuilt runner (Apache-2.0) and [bundled configuration parsers](docs/CONFIG-PARSER-LICENSES.txt).

<!-- Project view counter -->
<img src="https://count.getloli.com/@MaxMiksa-FlashPeek?theme=3d-num&length=7&darkmode=auto" width="1" height="1" alt="" />

<!-- Global view counter (aggregates into MaxMiksa profile README) -->
<img src="https://count.getloli.com/@MaxMiksa?theme=3d-num&length=7&darkmode=auto" width="1" height="1" alt="" />
