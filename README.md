<p align="center">
  <img src="assets/banners/flashpeek-hero.png" alt="FlashPeek — Press Space to preview files on Windows" width="100%" />
</p>

<p align="center">
  <a href="https://github.com/MaxMiksa/flashpeek/releases/latest"><img alt="Latest Release" src="https://img.shields.io/github/v/release/MaxMiksa/flashpeek?label=Release&amp;color=2563eb&amp;logo=github&amp;logoColor=white" /></a>
  <img alt="Platform" src="https://img.shields.io/badge/Windows-10%20%7C%2011%20x64-0ea5e9" />
  <a href="LICENSE"><img alt="License" src="https://img.shields.io/badge/License-MIT-10b981" /></a>
  &nbsp;
  <a href="README.zh-CN.md"><img alt="简体中文" src="https://img.shields.io/badge/%E7%AE%80%E4%BD%93%E4%B8%AD%E6%96%87-1f2937" /></a>
</p>

<p align="center">
  <strong>Press <code>Space</code> to preview files on Windows — low idle memory, built-in Office previews, and in-place text editing.</strong>
  <br />
  Select any file or folder in File Explorer or on the desktop and press <strong>Space</strong>, run <code>flashpeek &lt;path&gt;</code> from your terminal, or integrate any app via the standard <a href="docs/host-protocol.md">host protocol</a>.
</p>

---

https://github.com/user-attachments/assets/517e9235-564e-4878-a099-95667c4eca1e

<p align="center">
  <sub>▶ 66s Product Film (1080p · 24 fps) · Music: "Chill Wave" by Kevin MacLeod (CC BY 4.0)</sub>
</p>

---

## Why FlashPeek

| Pillar | What Makes It Different |
| :--- | :--- |
| **Space to preview** | Select an item in Explorer or on the desktop, or pass a local path on the command line. Apps can also send read-only snapshots via the [host protocol](docs/host-protocol.md). |
| **[Smart mode](#performance--comparison)** | Only the tray listener runs in cold standby. FlashPeek preloads preview components when File Explorer comes to the foreground. |
| **Built-in formats** | Preview Markdown, code, Office, PDF, SQLite, notebooks, images, media, and archive listings without installing Office or WPS. |
| **In-place editing** | Press `Ctrl+E` to edit writable text. Plain text and common source files autosave; most configuration files require `Ctrl+S`. Use `--read-only` to prevent edits. |

<p align="center">
  <img src="assets/screenshots/hero-markdown.svg" alt="FlashPeek rendering Markdown with tables, Mermaid flowchart, and LaTeX math" width="780" />
</p>

---

## Quick Start

Download [**FlashPeek.zip**](https://github.com/MaxMiksa/flashpeek/releases/latest/download/FlashPeek.zip) from [GitHub Releases](https://github.com/MaxMiksa/flashpeek/releases/latest) and extract the entire archive into a new folder. **To enable Space preview, choose the launcher by the files you see:**

| In the extracted folder | Double-click |
| :--- | :--- |
| `FlashPeekWorker.exe` is present (native builds such as v0.4.0) | **`FlashPeek.exe`**. Leave `FlashPeekWorker.exe` beside it; do not launch the worker separately. |
| `FlashPeekHotkey.exe` is present (v0.2.6) | **`FlashPeekHotkey.exe`**, not the `FlashPeek.exe` beside it |

The [PowerShell installer](install.ps1) only works with releases that include `FlashPeek-Setup.exe`. The instructions below describe **native v0.4.0**; older builds may use different shortcuts and save rules.

### Basic workflow

1. Start the launcher shown above. Look for the tray icon; no main window opens.
2. Select a local file or folder in File Explorer or on the desktop and press **`Space`**.
3. Press **`Esc`** to close or **`Alt+←` / `Alt+→`** to step through neighboring files. In a media preview, `Space` plays or pauses.

**Browse a folder:** Double-click an entry or select it and press `Enter` to open it in the same window. In reading mode, press `Backspace` or `Esc` to go back one level. Use `flashpeek --new-window <path>` for side-by-side previews.

**Preview the clipboard:** Press **`Ctrl+Alt+V`**, choose **Preview Clipboard** in the tray, or run `flashpeek --clipboard`. If you copied files in Explorer, the preview opens the first item. Copied images and plain text are read-only. “Copy as path” produces text; pass the path to the CLI to open the file instead.

Select multiple local files in File Explorer and press **`Space`** to start at the focused file. Use **`←` / `→`** or the top-bar buttons to cycle through the selected files in view order. Use **`Alt+←` / `Alt+→`** when arrows page or seek within the preview, and save any edits before switching.

<details>
<summary>Keyboard shortcuts, tray options &amp; updates</summary>

| Shortcut | Action |
| :--- | :--- |
| `Space` / `Esc` | Close or go back while reading. Space inserts a space while editing and toggles media playback. |
| `←` / `→` or `Alt+←` / `Alt+→` | Navigate files. In PDFs, arrows turn pages; hold `Alt` to switch files. |
| `Ctrl+E` / `Ctrl+S` | Toggle text editing or Markdown source, and save. SVG source is view-only. |
| `Ctrl+F` | Search text or PDF. Markdown and SVG switch to source view. |
| `Alt+Enter` | Toggle full screen |
| `Ctrl+Plus` / `Ctrl+Minus` / `Ctrl+0` | Zoom in, out, or reset without resizing the window |
| `Ctrl+Shift+T` | Toggle always on top |
| `Ctrl+C` | Copy an image, the current video frame, or PDF text |
| `R` / `L` · `I` | Rotate an image clockwise / counterclockwise, or show image information |

- **Tray menu**: Choose Smart, Instant or Low-memory mode, check for updates, or exit.
- **Portable updates**: Save your edits, close previews and exit from the tray before extracting the new ZIP to a fresh folder. Do not mix files or run both tray apps at once.

</details>

---

## Supported Formats

**HTML pages (v0.3.1 and later):** Space, opening a folder entry, and ordinary CLI opens send local fixed-drive `.html` and `.htm` files to the default browser. FlashPeek requests foreground focus once without pinning the browser. The browser controls window reuse and may run scripts. Refresh there after edits. If dispatch fails, FlashPeek shows source. Use `FlashPeek.exe --wait --read-only file.html` (`--read-only` alone can still launch the browser) for untrusted source. Host-supplied text stays in source view.

| Category | Built-in Capabilities |
| :--- | :--- |
| **Markdown, Tables & Code** | Rendered Markdown (offline LaTeX math, Mermaid diagrams, collapsible outline), CSV/TSV aligned tables, UTF-8 / UTF-16 with BOM / GBK text (Head/Tail & chunked paging for > 160 KiB files), syntax-highlighted source code |
| **Office (Read-only)** | `.docx`, `.xlsx` (multi-sheet, styles, merged cells), `.pptx` (slide outline) with zero Office/WPS dependency; bounded text extraction for legacy `.doc` / `.xls` / `.ppt` |
| **SQLite (Read-only)** | Browse tables in `.sqlite`, `.sqlite3`, and SQLite `.db` files; up to 200 rows and 16 columns per table, with BLOB sizes instead of contents |
| **Jupyter Notebooks (Read-only)** | Browse Markdown, code, and saved outputs in v4 `.ipynb` files without executing cells |
| **E-books & OpenDocument (read-only)** | Extract text from EPUB XHTML chapters and text and tables from ODT, ODS and ODP files without reproducing the original layout |
| **PDF** | On-demand multi-page rendering, zoom, page jump, collapsible thumbnail sidebar, and per-page selectable text extraction |
| **Graphviz (read-only)** | `.dot` / `.gv` source with node and edge counts for supported simple graphs, not a rendered layout |
| **Images, Vector & Fonts** | JPEG, PNG, WebP, BMP, GIF, ICO, TIFF, SVG, flattened RGB or grayscale PSD previews, HEIC/AVIF with installed codecs, embedded previews from some camera RAW files, and `.ttf` / `.otf` fonts |
| **Audio & Video** | MP3, WAV, M4A, FLAC, OGG, AAC, WMA, MP4, M4V, MOV, WebM, MKV, AVI, and WMV, subject to Windows codec support. Seek, adjust volume, step video frames (`,` / `.`), or copy the current frame. |
| **Folders & Archives (read-only)** | Browse folders, inspect ZIP, RAR, 7z, TAR, TGZ, and ISO listings, and view GZ, BZ2, and XZ metadata. Archive entries cannot be opened directly. |

Unsupported, cloud-only, unreadable, or oversized items show a status message. Open and Locate actions are available when the file permits them.

SQLite preview uses Windows' built-in SQLite engine. Close the writing app and checkpoint or export a standalone copy if the database still needs its journal or WAL sidecars; FlashPeek never recovers or modifies it.

**Jupyter Notebooks (`.ipynb`, v4)** open read-only. Read Markdown, code with its language and execution count, and saved plain text, streams, and error summaries. No kernel starts and no HTML, scripts, or image outputs are loaded. The reader accepts files up to 4 MiB and shows at most 200 cells; it reports clipped or omitted content.

---

## Inline Editing & Safety

**Just looking?** Use `flashpeek --read-only <path>` to prevent changes. For eligible local files, press `Ctrl+E` to edit or `Ctrl+S` to save immediately. External `.previewreq` snapshots are always read-only.

- **Autosave:** Markdown, plain text, logs, and common source files (including `.ts`, `.py`, `.cpp`, and `.ps1`) can be written about 450 ms after you stop typing, before you close the window.
- **Manual save:** JSON, YAML, TOML, INI, XML, `.env`, `.gitignore`, and similar files require `Ctrl+S`. Check the syntax yourself; FlashPeek does not validate configuration syntax.
- **Encoding and size:** Only complete text previews are editable. Both the original and the saved file must fit within 160 KiB. Saving writes UTF-8 and can normalize mixed line endings. Use read-only mode to preserve other encodings or mixed endings.
- **Conflicts and drafts:** Clean local previews try to reload when the source changes. With a draft, autosave pauses so you can copy your work before reloading. Unsaved changes block closing and file switches.

<p align="center">
  <img src="assets/screenshots/preview-code.svg" alt="Syntax-highlighted TypeScript code preview" width="760" />
</p>

[Manual-save list, read-only restrictions, and save failures](docs/text-autosave.md).

---

## Performance & Comparison

Preview v1.1 · Windows 11, 100 Hz · Three attempts per file on the same PC. FlashPeek (Smart) was measured in cold standby for idle memory and after Explorer prewarming for opening time.

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/charts/benchmark-comparison-dark.svg">
    <source media="(prefers-color-scheme: light)" srcset="assets/charts/benchmark-comparison-light.svg">
    <img src="assets/charts/benchmark-comparison-light.svg" alt="Cold idle memory, preview latency and private memory for TS, log, PNG and 4K MP4 in FlashPeek, WinQuickLook, QuickLook and PowerToys Peek" width="100%">
  </picture>
</p>

The chart shows four files with comparable results across all apps. For 4K MP4, timing ends at the first nonblank preview frame, not playback. Percentages compare FlashPeek with the lowest other median in each group.

<details>
<summary><strong>View the full chart and data table for all 12 files</strong></summary>

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/charts/benchmark-details-dark.svg">
    <source media="(prefers-color-scheme: light)" srcset="assets/charts/benchmark-details-light.svg">
    <img src="assets/charts/benchmark-details-light.svg" alt="Cold standby, opening time and private memory across four previewers and 12 files" width="100%">
  </picture>
</p>

File rows show **time to visible content / private memory 500 ms after the keypress**. Timing starts at Space and ends at a sustained 90% match with the preview’s own reference frame. For 4K video, timing ends at the first nonblank preview frame, not playback.

<!-- preview-v1:start -->
| Benchmark | FlashPeek (Smart) | WinQuickLook | QuickLook | PowerToys Peek |
| :--- | ---: | ---: | ---: | ---: |
| Idle working set | **0.2 MiB** | 107.7 MiB | 113.5 MiB | 159.2 MiB |
| Idle private memory | **1.8 MiB** | 81.1 MiB | 85.9 MiB | 85.1 MiB |
| Small text | **23.6 ms / 4.2 MiB** | No window | 367.4 ms / 341.4 MiB | 399.1 ms / 1289.1 MiB |
| 1,400-line TS | **23.3 ms / 4.4 MiB** | 79.0 ms / 631.9 MiB | 378.5 ms / 324.9 MiB | 611.5 ms / 476.9 MiB |
| Long Markdown | **26.3 ms / 5.2 MiB** | 198.8 ms (source) / 457.8 MiB | 763.9 ms / 323.0 MiB | 271.3 ms / 1634.7 MiB |
| 32 MiB log | **24.9 ms / 4.8 MiB** | 756.7 ms / 458.6 MiB | 762.3 ms / 307.0 MiB | 9953.6 ms / 556.5 MiB |
| Large CSV | **27.4 ms / 4.9 MiB** | No window | 406.9 ms / 285.1 MiB | 655.5 ms / 2671.3 MiB |
| 12 MP PNG | **58.3 ms / 10.4 MiB** | 138.6 ms / 591.1 MiB | 380.0 ms / 453.5 MiB | 184.4 ms / 470.5 MiB |
| 24 MP JPEG | **116.7 ms / 9.4 MiB** | No window | 413.8 ms / 611.1 MiB | 261.6 ms / 775.9 MiB |
| PDF | **152.3 ms / 4.5 MiB** | No window | 869.5 ms / 381.5 MiB | 1168.3 ms / 494.4 MiB |
| Large DOCX | **29.2 ms / 4.5 MiB** | No window | Info only | 3234.2 ms / 350.9 MiB |
| Large XLSX | **33.7 ms / 4.4 MiB** | No window | Info only | 1 valid run |
| TAR.GZ | **36.4 ms / 4.4 MiB** | Info only | 456.0 ms / 403.4 MiB | 671.9 ms / 565.2 MiB |
| 4K MP4 (first preview frame) | **19.5 ms / 4.7 MiB** | 74.9 ms / 884.5 MiB | 134.2 ms / 973.7 MiB | 478.0 ms / 472.3 MiB |
<!-- preview-v1:end -->

We repeated missing measurements with longer timeouts (8–19 seconds). Medians require at least two valid runs. A properties card or a missing window does not count as a preview. WinQuickLook’s Markdown source timing is listed separately. Peek’s UI restarted during testing. Its memory figures include the PowerToys host.

[Methodology](docs/unified-preview-v1.md) · [Results](docs/benchmarks/preview-v1/current.csv) · [Recheck trials](docs/benchmarks/preview-v1/recheck-trials.csv)

</details>

---

## CLI & External App Integration

With the FlashPeek folder on your `PATH`, invoke `flashpeek` from PowerShell, Command Prompt, scripts, or AI assistants:

```powershell
flashpeek README.md                  # Preview (editable if supported)
flashpeek .\docs --read-only         # Force read-only preview
flashpeek .\report.pdf --wait        # Wait until the preview window closes
flashpeek .\a.png --new-window       # Open side-by-side in a new window
flashpeek --clipboard                # Preview clipboard contents
flashpeek --close                    # Request close (resident instance first)
```

Options: `--read-only` · `--new-window` · `--wait` · `--clipboard` · `--resident` · `--close` · `--help`

Apps can pass an authorized local path to the CLI. If the viewer should not access the original, send a read-only snapshot via the [host protocol](docs/host-protocol.md).

---

## Build from Source & License

Building from source requires Visual Studio C++20 x64 Build Tools and the Windows SDK (no Node.js, Rust, .NET, or external runtime required). Run `.\scripts\Build-Native.ps1 -OutputDir dist\release -PackageZip` to compile and create `dist\release\FlashPeek-Native.zip`. See [**docs/development.md**](docs/development.md) for details.

FlashPeek is released under the [MIT License](LICENSE).

## Documentation & community

[Documentation](docs/README.md) · [CLI reference](docs/cli.md) · [Privacy](docs/privacy.md) · [Troubleshooting](docs/troubleshooting.md) · [Get help](SUPPORT.md)

[Contributing](CONTRIBUTING.md) · [Roadmap](docs/roadmap.md) · [Changelog](CHANGELOG.md) · [Report a vulnerability privately](SECURITY.md) · [Third-party notices](THIRD-PARTY-NOTICES.md)

<!-- Project view counter -->
<img src="https://count.getloli.com/@MaxMiksa-FlashPeek?theme=3d-num&length=7&darkmode=auto" width="1" height="1" alt="" />

<!-- Global view counter (aggregates into MaxMiksa profile README) -->
<img src="https://count.getloli.com/@MaxMiksa?theme=3d-num&length=7&darkmode=auto" width="1" height="1" alt="" />
