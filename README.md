<p align="left">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/icons/preview-dark.svg">
    <source media="(prefers-color-scheme: light)" srcset="assets/icons/preview-light.svg">
    <img src="assets/icons/preview-light.svg" alt="Preview Logo" width="56" height="56">
  </picture>
</p>

# Preview

A fast, self-contained file and folder previewer for Windows. Select an item in File Explorer or on the desktop and press **Space**, invoke `preview <path>` from the command line, or connect any external app via the [host protocol](docs/host-protocol.md). Preview opens in the center of the screen's usable area and takes keyboard focus. Press **Esc** to close, or **Space** again when not editing.

## Download and install

Preview ships in two forms:

- **Portable ZIP (`Preview.zip`)**: Extract the `Preview` folder anywhere and run directly. Portable builds do not enable automatic updates.
- **Windows Installer (`Preview.iss` / `Preview-Setup.exe`)**: Installs `Preview`, optionally adds the installation folder to your user `PATH` for the `preview` CLI, optionally enables Windows sign-in startup for `PreviewHotkey.exe`, and enables background update checks via `PreviewUpdater.exe`.

### File Explorer and the desktop

Double-click `PreviewHotkey.exe` to enable previews for this Windows session. A lightweight tray icon shows running status and lets you toggle **Instant resident** mode (default on for ~37–40 ms opening; turn off for low-memory mode ≤ 10 MB idle), sign-in startup, font preview, update checks (installed builds), or exit. To manage it from PowerShell, run `.\PreviewHotkey.exe --enable`, `--disable`, `--status`, or `--stop`. If another previewer also uses plain **Space**, exit it or change its shortcut before enabling Preview.

Select one local file or folder in File Explorer or on the desktop and press **Space**. Supported text files can be edited in Preview. The shortcut does not apply to file dialogs, search boxes, or rename fields.

### Command-line interface (CLI)

With the Preview folder on your `PATH`, run `preview` (or `Preview.exe`) from PowerShell, Command Prompt, scripts, or AI assistants:

```powershell
preview README.md
preview .\docs --read-only
preview .\report.pdf --wait
preview --close
preview --help
preview --version
```

Supported options:

- `--read-only`: Force read-only preview (disables autosave and `Ctrl+S` write-back).
- `--new-window`: Open in an independent preview window for side-by-side comparison.
- `--wait`: Wait until the preview window closes before exiting.
- `--lang <zh|en>`: Override the interface language.
- `--close`: Dismiss the currently active preview window.
- `-h` / `--help`, `-v` / `--version`: Print usage or version information.

When a target file is cloud-only, locked, or permission-restricted, CLI displays the same compact status card as File Explorer instead of failing silently, and supports both Open and Locate actions.

### External apps

Any external application can integrate with Preview using the standard [host protocol](docs/host-protocol.md) or the CLI, without requiring `PreviewHotkey.exe`.

### Updates

- **Installed builds**: `PreviewHotkey.exe` checks for updates in the background and records pending updates so the tray icon and preview top bar show a subtle update prompt. `PreviewUpdater.exe --check` checks manually and `PreviewUpdater.exe --update` verifies SHA-256 checksums, applies the update, and cleans up temporary installer files.
- **Portable builds**: Close the preview window, stop `.\PreviewHotkey.exe --stop` if running, replace the folder contents, and restart the listener.

## Supported content

Preview is self-contained across File Explorer, the desktop, CLI, and external hosts, and never falls back to external preview apps:

- **Documents, tables & code**: Rendered Markdown (`.md`, `.markdown`, including offline math formulas and common Mermaid diagrams), CSV/TSV aligned table preview (with source toggle), UTF-8 / UTF-16 / GBK / GB18030 plain text with Head/Tail and chunked paging for files over 160 KiB, and syntax-highlighted source code.
- **Office documents (read-only)**: `.docx` (headings, paragraphs, lists, tables, and bounded embedded images), `.xlsx` (multi-sheet cached values with column widths, styles, and merged cells), and `.pptx` (numbered slides with slide outline navigation) with zero Office/WPS dependency. Legacy binary Office formats (`.doc`, `.xls`, `.ppt`) attempt bounded lightweight text extraction and fall back to a clear status card when encrypted or unreadable.
- **PDF**: Multi-page PDF preview with on-demand page rendering, zoom, page jump, collapsible thumbnail sidebar, keyboard/wheel navigation (`←`/`→`, `PageUp`/`PageDown`), and on-demand per-page selectable text extraction (`Ctrl+Shift+C`).
- **Images, vector graphics & fonts**: Static and animated images (JPEG up to 50 MP, PNG, WebP, BMP, GIF, ICO, TIFF, SVG, WIC-supported HEIC/AVIF, and camera RAW embedded thumbnails) with zoom, drag-to-pan, 90° rotation, and `Ctrl+C` image copy. Font preview (`.ttf`/`.otf`) is opt-in (off by default to keep overhead minimal) and can be toggled from the tray menu.
- **Audio & video playback**: Local playback with play/pause (`Space`), frame stepping (`,`/`.`), `Ctrl+C` current frame copy, seek bar, duration, volume, and mute for common audio (`.mp3`, `.wav`, `.m4a`, `.flac`, `.ogg`, `.aac`, `.wma`) and video (`.mp4`, `.m4v`, `.mov`, `.webm`, `.mkv`) formats. Oversized videos or unsupported codecs automatically fall back to a poster frame or a clear status card.
- **Folders & archives (read-only)**: Breadth-first folder overview (top-level items first, sortable by name/size/modified time, paginated, showing cloud placeholders) and read-only catalog inspection for `.zip` (with Windows OEM/GBK filename support), `.rar` (RAR4/RAR5), `.7z`, and `.tar`/`.gz`/`.tgz`/`.bz2`/`.xz` archives, including bounded single-entry preview for text, images, PDF, Office, light media, and 1-level nested archives without full extraction.

When a local file is unsupported, exceeds current preview limits, or fails to load, Preview opens a compact status card explaining why and offering the standard Open or Locate action.

## Comparison with alternatives

Preview focuses on minimal idle residency, fast progressive first-screen loading, built-in editing with safety checks, and zero external plugin or Office dependencies. See [docs/competitor-comparison.md](docs/competitor-comparison.md) for the full breakdown.

### Feature comparison

| Feature | Preview | QuickLook (QL-Win) | PowerToys Peek | WinQuickLook |
| :--- | :--- | :--- | :--- | :--- |
| **License & model** | Open-source (MIT), self-contained | Open-source (GPL), plugin-based | Open-source (MIT), PowerToys module | [Open-source (Apache-2.0)](https://github.com/polymind-inc/WinQuickLook) |
| **Entry points** | Explorer/Desktop (`Space`), native CLI, standard host protocol | Explorer/Desktop + 3rd-party file managers | Explorer (`Ctrl+Space` / `Shift+Space`) | Explorer/Desktop |
| **Direct editing & save** | **Yes** — autosave for text/configs (with syntax validation), `Ctrl+S` for code, conflict protection | No (preview only) | No (copy text only) | No (preview only) |
| **Markdown & code** | Rendered Markdown (offline math & Mermaid, `Ctrl+E` edit, outline), `Ctrl+F` search, CSV/TSV tables, Head/Tail chunked large text | Plain text built-in; code & Markdown mostly via plugins | Monaco Editor (150+ languages) & rendered Markdown | Markdown source and code highlighting in tested build |
| **Office & PDF** | Zero-dependency DOCX/XLSX/PPTX (+ bounded legacy `.doc`/`.xls`/`.ppt`) & multi-page PDF with native thumbnails and text copy | Office requires plugins / system handlers; native PDF | Relies on Windows preview handlers; native PDF | Office via Windows preview handlers; built-in PDF viewer |
| **Images, media & fonts** | Static/animated images, SVG, WIC HEIC/AVIF, RAW thumbnails, zoom/rotate/copy; local audio/video with frame step & copy; opt-in font preview | Common images/media (some formats depend on codecs/plugins) | Common images (incl. SVG/QOI) & basic media | Common images & basic media |
| **Archives & folders** | Progressive paginated folder overview; ZIP/RAR/7z/TAR browsing with bounded single-entry & nested preview | Archive browsing via plugins | Folder summary only (no archive browsing) | Folder summary; ZIP showed no entries in testing |
| **Window workflow** | Global zoom (`Ctrl +/-/0`), arrow-key neighbor stepping, pin & side-by-side windows, dual residency mode (instant resident / low-memory exit-on-close) | Borderless window, arrow-key stepping, plugin ecosystem | Pin window for side-by-side comparison | Minimal native Win11 UI |

### Performance & memory comparison

Measured on the same Windows 11 machine: [Preview](docs/benchmarks/windows-2026-11-30-loading-arch.md) ([release benchmarks](docs/benchmarks/windows-2026-11-30-after.md)), [QuickLook and PowerToys Peek](docs/benchmarks/windows-2026-11-28-after.md), and [WinQuickLook](docs/benchmarks/windows-2026-11-30-winquicklook.md). WinQuickLook was tested from an unpackaged source build using Explorer **Space**, not the Store package or a CLI. Its times are medians to a visible matching title, not to the first frame of content; memory values during use are peak private memory. Different entry points and preview results make these figures a reference, not a speed ranking.

| Metric | Preview (Instant resident, default) | QuickLook 4.5.0 (measured) | PowerToys Peek 0.97.2 (measured) | WinQuickLook 3.11.11 (measured) |
| :--- | :--- | :--- | :--- | :--- |
| **Idle resident memory** | **89.1 MB WS / 78.2 MB private** (Low-memory mode: **9.5 / 1.6 MB**) | 115.9 MB WS / 85.5 MB private | 104.7 MB WS / 78.4 MB private (+ shared host) | 129.8 MB WS / 97.0 MB private |
| **Small text open / memory** | **38 ms / 161 MB** (Low-memory mode: 293 ms / 84 MB) | 475 ms / 435 MB (cold 1,431 ms) | 876 ms / 467 MB (cold 901 ms) | No visible preview in 5/5 attempts |
| **1,400-line code file** | **88 ms / 170 MB** | 471 ms / 428 MB | 851 ms / 572 MB | 88 ms / 212 MB (highlighted TypeScript) |
| **Long Markdown / 600-row table** | **66 ms / 152 MB**; table **63 ms / 148 MB** (rendered) | 496 ms / 586–690 MB | 852–853 ms / 381–413 MB | 85 ms / 415 MB; 62 ms / 464 MB (both source view) |
| **32 MiB log** | **42 ms / 168 MB** (Head/Tail & chunked) | 880 ms / 504 MB | 849 ms / 848 MB | 564 ms / 497 MB |
| **12 MP PNG / 24 MP JPEG** | **164 ms / 182 MB**; JPEG **115 ms / 180 MB** | 453–474 ms / 517–628 MB | 850–875 ms / 307–308 MB | PNG 132 ms / 477 MB; JPEG had no visible preview in 5/5 attempts |
| **PDF (first page)** | **192 ms / 215 MB** (24p thumb + paging peak 172 MB in low-memory) | 648 ms / 505 MB | 853 ms / 508 MB | No visible preview in 5/5 single-page attempts |
| **Heavy formats (folder / PPTX / 4K)** | Folder **38 ms / 146 MB**; 12-slide PPTX **63 ms / 141 MB**; 4K video **244 ms / 261 MB** | 4K video 546 ms / 1,202 MB (Office via plugins) | 4K video 876 ms / 516 MB (Office via handlers) | 12-folder summary 106 ms / 453 MB; no visible PPTX preview in 5/5 attempts; 4K player title 113 ms / 686 MB |
| **Rapid 6-image burst** | Final frame **278 ms** (visible title **88 ms**), peak **253 MB** | 288 ms, peak **1,051 MB** | Not tested (CLI limitation) | Not tested |
| **Resource release on close** | Hides for instant reuse and **auto-reclaims to 80.9 MB private** after heavy browsing (Low-memory mode exits to **0 viewer processes**) | Retains ~85–116 MB+ managed memory on hide | Retains PowerToys shared host & UI | Hid in 12 ms (median); one process remained, with 560 MB private at 300 ms after 4K |

WinQuickLook's TXT, JPEG, PDF, and PPTX failures on this machine came from a file-association icon error before the window appeared, not from a confirmed lack of format support.

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/charts/benchmark-comparison-dark.svg">
    <source media="(prefers-color-scheme: light)" srcset="assets/charts/benchmark-comparison-light.svg">
    <img src="assets/charts/benchmark-comparison-light.svg" alt="Windows 11 benchmark comparison: Preview vs QuickLook vs PowerToys Peek vs WinQuickLook" width="100%">
  </picture>
</p>

## Use the preview window

Preview opens on the active monitor (following File Explorer or the pointer) at no more than two thirds of that screen's width and height. Images fit without being stretched or cropped. Short documents open compactly, prose wraps to a readable width, and code and tables get more width when needed. Longer documents scroll. The opening limits do not restrict manual resizing; the text follows the window width.

By default the title bar is hidden while keeping the top edge draggable. Move the pointer into the top quarter to reveal the file name and size. The action icons remain visible: hover over one to see its name and shortcut. Use **Ctrl+Shift+O** to open or show the original file, **Ctrl+Shift+H** to pin or auto-hide the bar, **Ctrl+Shift+T** to keep the window always on top (new previews open in a separate window while pinned for side-by-side comparison), **Ctrl+`+` / Ctrl+`-` / Ctrl+`0`** to scale both content and window size together within the monitor work area, and **Ctrl+F** for in-page search across text, Markdown, Office documents, folders, and archives. Use **Alt+← / Alt+→** (or **← / →** when not editing, paging PDF, or zoomed in) to step through neighboring files in the same folder.

If Windows keeps focus in the original file list, **Esc** and **Space** still work on the same selected item. Preview does not take focus back after you switch apps. In **Instant resident** mode (default), closing hides the pre-warmed window and clears the previous view for instant reuse; switching to **Low-memory** mode from the tray returns to exit-on-close with only the lightweight shortcut listener (~9.4 MB working set / 1.6 MB private) remaining in the background. Preview never replaces the built-in Explorer preview pane.

Long Markdown previews render the sections near the viewport as you scroll. Expensive blocks and very large source views use plain text; this does not change which files you can edit or save. See the [performance measurements and loading strategy](docs/preview-performance.md) and [Windows preview benchmark](docs/windows-preview-benchmark.md).

## Edit text

Editable Markdown opens in **Preview** mode. Click the **Edit** or **Preview** icon, or press **Ctrl+E** to switch between formatted Markdown and its source. Click the text of other editable files to edit them. **Ctrl+Z** undoes and **Ctrl+Y** redoes changes until you close Preview. If the file changes on disk, Preview keeps your draft instead of overwriting the other changes and offers quick actions to copy your draft or reload the latest version from disk.

All entry points use the same save modes and config syntax validation for complete, writable UTF-8 files up to 160 KiB (unless `--read-only` is specified):

- **Autosave**: `.md`, `.markdown`, `.txt`, `.text`, `.rst`, `.adoc`, `.org`, `.log`, `.csv`, `.tsv`, extensionless `README` and `LICENSE`, `.json`, `.jsonc`, `.yaml`, `.yml`, `.toml`, `.ini`, `.gitignore`, `.gitattributes`, and `.env.example`. Structured configs with invalid syntax stay in the editor without being written to disk across all entry points.
- **Ctrl+S only**: `.js`, `.ts`, `.tsx`, `.jsx`, `.py`, `.sh`, `.ps1`, `.html`, `.css`, `.scss`, `.less`, `.xml`, `.sql`, `.rs`, `.go`, `.java`, `.cs`, `.cpp`, `.c`, `.h`, `.hpp`, `.bat`, `.cmd`, `.vue`, `.svelte`, `Dockerfile`, and `Makefile`. Closing the preview never saves a manual draft on your behalf.
- Other source files, non-UTF-8 encodings, actual `.env` variants, Office documents, archives, folders, images, truncated previews, mixed line endings, and redirected or hard-linked files are read-only with a clear reason banner. See [local memory measurements](docs/text-autosave.md).

## Build and test on Windows

1. Download [NSH 0.7.2 for Windows x64](https://github.com/longbridge/nsh/releases/tag/v0.7.2), verify its published SHA-256, and extract the distribution with both `bin` and `runtime`.
2. Install the Visual Studio C++ x64 Build Tools and a Windows 10 or 11 SDK (to compile the launcher, shortcut listener, and media helper).
3. Run tests and build from the repository root:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\Test-Preview.ps1 -NshExe 'C:\path\to\nsh\bin\nsh.exe'
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\Build-Preview.ps1 -NshExe 'C:\path\to\nsh\bin\nsh.exe' -OutputDir .\dist
# Optional: build with the custom-cache resident runner (requires MSVC Rust toolchain):
powershell -NoProfile -ExecutionPolicy Bypass -File .\windows\launch\Build-ResidentPreview.ps1 -NshExe 'C:\path\to\nsh\bin\nsh.exe' -OutputDir .\dist\resident -BuildDir .\.validation-runtime\resident-build
```

This uses the official prebuilt Windows runtime and the Windows .NET Framework C# compiler bundled with the OS. No local Rust compilation or third-party runtime is required. The build produces `Preview.zip`, an unpacked `Preview` folder, and `Preview.iss` (plus `Preview-Setup.exe` when Inno Setup `ISCC.exe` is installed).

To generate the local multi-format test dataset (`test-data/`, git-ignored) with small/medium/large samples across all supported types and edge cases:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\Generate-TestDataset.ps1 -Clean
```

Preview source is [MIT-licensed](LICENSE). The archive includes notices for NSH's prebuilt runner (Apache-2.0) and the [bundled configuration parsers](docs/CONFIG-PARSER-LICENSES.txt).

<!-- Global view counter -->
<img src="https://komarev.com/ghpvc/?username=MaxMiksa&color=ffa657&style=flat-square&label=VIEWS" width="1" height="1" alt="" />
