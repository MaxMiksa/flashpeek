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

Double-click `PreviewHotkey.exe` to enable previews for this Windows session. To start it now and automatically at Windows sign-in, run `.\PreviewHotkey.exe --enable` from the Preview folder in PowerShell. Run `.\PreviewHotkey.exe --disable` to stop it and turn off automatic startup. If QuickLook or PowerToys Peek also uses plain **Space**, disable or change that shortcut in the other app.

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
- `--wait`: Wait until the preview window closes before exiting.
- `--lang <zh|en>`: Override the interface language.
- `--close`: Dismiss the currently active preview window.
- `-h` / `--help`, `-v` / `--version`: Print usage or version information.

### External apps

Any external application can integrate with Preview using the standard [host protocol](docs/host-protocol.md) or the CLI, without requiring `PreviewHotkey.exe`.

### Updates

- **Installed builds**: `PreviewUpdater.exe --check` checks for updates and `PreviewUpdater.exe --update` verifies SHA-256 checksums before applying an update.
- **Portable builds**: Close the preview window, stop `.\PreviewHotkey.exe --stop` if running, replace the folder contents, and restart the listener.

## Supported content

Preview is self-contained across File Explorer, the desktop, CLI, and external hosts, and never falls back to external preview apps:

- **Documents & code**: Rendered Markdown (`.md`, `.markdown`), UTF-8 plain text, and syntax-highlighted source code.
- **Office documents (read-only)**: `.docx` (headings, paragraphs, lists, tables), `.xlsx` (multi-sheet cached values up to 120 × 24 per sheet), and `.pptx` (numbered slides in presentation order) with zero Office/WPS dependency. Legacy binary Office formats (`.doc`, `.xls`, `.ppt`) and password-protected files display a clear status card.
- **PDF**: Multi-page PDF preview with on-demand page rendering and button/keyboard navigation (`←`/`→`, `PageUp`/`PageDown`).
- **Static images**: JPEG (up to 50 MP), PNG, WebP, BMP, first-frame GIF, ICO, and TIFF. Large images are downscaled before display.
- **Audio & video playback**: Local playback with play/pause, seek bar, duration, volume, and mute for common audio (`.mp3`, `.wav`, `.m4a`, `.flac`, `.ogg`, `.aac`, `.wma`) and video (`.mp4`, `.m4v`, `.mov`, `.webm`, `.mkv`) formats using bounded staged copies. Unsupported codecs fall back to a poster frame or status card.
- **Folders & archives (read-only)**: Folder overview (file/folder counts, total size, bounded directory listing) and read-only catalog inspection for `.zip`, `.rar` (RAR4/RAR5), and `.7z` archives (up to 500 entries, never extracted to disk).

When a local file is unsupported, exceeds current preview limits, or fails to load, Preview opens a compact status card explaining why and offering the standard Open or Locate action.

## Use the preview window

Preview opens at no more than two thirds of its screen's width and height. Images fit without being stretched or cropped. Short documents open compactly, prose wraps to a readable width, and code and tables get more width when needed. Longer documents scroll. The opening limits do not restrict manual resizing; the text follows the window width.

By default the title bar is hidden. Move the pointer into the top quarter to reveal the file name and size. The action icons remain visible: hover over one to see its name and shortcut. Use **Ctrl+Shift+O** to open or show the original file, and **Ctrl+Shift+H** to pin or auto-hide the bar. Preview remembers the choice across entry points.

If Windows keeps focus in the original file list, **Esc** and **Space** still work on the same selected item. Preview does not take focus back after you switch apps. The window process exits on close. Only the lightweight shortcut listener stays in the background if enabled; it does not replace the built-in Explorer preview pane or preload files.

Long Markdown previews render the sections near the viewport as you scroll. Expensive blocks and very large source views use plain text; this does not change which files you can edit or save. See the [performance measurements and loading strategy](docs/preview-performance.md) and [Windows preview benchmark](docs/windows-preview-benchmark.md).

## Edit text

Editable Markdown opens in **Preview** mode. Click the **Edit** or **Preview** icon, or press **Ctrl+E** to switch between formatted Markdown and its source. Click the text of other editable files to edit them. **Ctrl+Z** undoes and **Ctrl+Y** redoes changes until you close Preview. If the file changes on disk, Preview keeps your draft instead of overwriting the other changes.

All entry points use the same save modes for complete, writable UTF-8 files up to 160 KiB (unless `--read-only` is specified):

- **Autosave**: `.md`, `.markdown`, `.txt`, `.text`, `.rst`, `.adoc`, `.org`, `.log`, `.csv`, `.tsv`, extensionless `README` and `LICENSE`, `.json`, `.jsonc`, `.yaml`, `.yml`, `.toml`, `.ini`, `.gitignore`, `.gitattributes`, and `.env.example`. Structured configs with invalid syntax stay in the editor without being written to disk.
- **Ctrl+S only**: `.js`, `.ts`, `.py`, `.sh`, `.ps1`, `Dockerfile`, and `Makefile`. Closing the preview never saves a manual draft on your behalf.
- Other source files, actual `.env` variants, Office documents, archives, folders, images, truncated previews, and redirected or hard-linked files are read-only. Files with mixed line endings stay read-only so Preview doesn't silently change their format. See [local memory measurements](docs/text-autosave.md).

## Build and test on Windows

1. Download [NSH 0.7.2 for Windows x64](https://github.com/longbridge/nsh/releases/tag/v0.7.2), verify its published SHA-256, and extract the distribution with both `bin` and `runtime`.
2. Install the Visual Studio C++ x64 Build Tools and a Windows 10 or 11 SDK (to compile the launcher, shortcut listener, and media helper).
3. Run tests and build from the repository root:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\Test-Preview.ps1 -NshExe 'C:\path\to\nsh\bin\nsh.exe'
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\Build-Preview.ps1 -NshExe 'C:\path\to\nsh\bin\nsh.exe' -OutputDir .\dist
```

This uses the official prebuilt Windows runtime and the Windows .NET Framework C# compiler bundled with the OS. No local Rust compilation or third-party runtime is required. The build produces `Preview.zip`, an unpacked `Preview` folder, and `Preview.iss` (plus `Preview-Setup.exe` when Inno Setup `ISCC.exe` is installed).

Preview source is [MIT-licensed](LICENSE). The archive includes notices for NSH's prebuilt runner (Apache-2.0) and the [bundled configuration parsers](docs/CONFIG-PARSER-LICENSES.txt).
