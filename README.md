# Preview

A quick file preview for Windows. Select a file in File Explorer, on the desktop, or in the [Better-Codex](https://github.com/MaxMiksa/better-codex) workspace tree and press **Space**. Preview opens in the center of the screen's usable area and takes keyboard focus. Press **Esc** to close, or **Space** again when not editing. While editing, **Space** types normally and **Esc** follows the normal save and discard checks.

## Download

Download the [Windows x64 ZIP](https://github.com/MaxMiksa/preview/releases/latest/download/BetterCodexPreview.zip) and extract the whole `BetterCodexPreview` folder.

### File Explorer and the desktop

Double-click `PreviewHotkey.exe` to enable previews for this Windows session. To start it now and automatically at Windows sign-in, run `.\PreviewHotkey.exe --enable` from the extracted folder in PowerShell. Run `.\PreviewHotkey.exe --disable` to stop it and turn off automatic startup. If QuickLook or PowerToys Peek also uses plain **Space**, disable or change that shortcut in the other app.

Select one local file in the file list or on the desktop. Supported text files can be edited in Preview, just as in the Better-Codex workspace tree. The shortcut does not apply to folders, file dialogs, search boxes, or rename fields.

### Better-Codex

Set `workspaceTreePreviewPath` to the absolute path to `BetterCodexPreview.exe` and reload the enhancement controller. This integration does not require `PreviewHotkey.exe`. Other apps can integrate using the [host protocol](docs/host-protocol.md).

### Update an existing installation

Close the preview and wait for it to exit. Stop the background shortcut with `.\PreviewHotkey.exe --stop` if it was running, then replace the whole folder (including `BetterCodexPreview.Runner.exe`, `PreviewRequestHost.exe`, `PreviewMedia.exe`, and `nsh`) and start the shortcut again. The Better-Codex preview path stays the same.

Preview displays rendered Markdown (`.md`, `.markdown`), static images (JPEG up to 50 MP, PNG, WebP, BMP, first-frame GIF, ICO, TIFF), single-page PDF previews (showing page 1 and total page count), UTF-8 text, and highlighted source. Large static images and PDFs are reduced before display. Supported local MP4/H.264 files show one cover frame, without audio or playback. Embedded Markdown images show their alt text instead of loading, and only HTTP(S) links can open in the browser.

Preview is self-contained across Explorer, the desktop, and Better-Codex and does not fall back to external preview apps. When a local file is unsupported, exceeds current preview limits, or fails to load, Preview opens a compact status card explaining why and offering the standard Open or Locate action.

## Use the preview window

Preview opens at no more than two thirds of its screen's width and height. Images fit without being stretched or cropped. Short documents open compactly, prose wraps to a readable width, and code and tables get more width when needed. Longer documents scroll. The opening limits do not restrict manual resizing; the text follows the window width.

By default the title bar is hidden. Move the pointer into the top quarter to reveal the file name and size. The action icons remain visible: hover over one to see its name and shortcut. Use **Ctrl+Shift+O** to open or show the original file, and **Ctrl+Shift+H** to pin or auto-hide the bar. Preview remembers the choice across entry points.

If Windows keeps focus in the original file list, **Esc** and **Space** still work on the same selected file. Preview does not take focus back after you switch apps. The window process exits on close. Only the lightweight shortcut listener stays in the background if enabled; it does not replace the built-in Explorer preview pane or preload files.

Long Markdown previews render the sections near the viewport as you scroll. Expensive blocks and very large source views use plain text; this does not change which files you can edit or save. To select or copy the entire Markdown source, switch to **Edit** when available or open the original file. See the [performance measurements and loading strategy](docs/preview-performance.md).

To reproduce the comparison against QuickLook and PowerToys Peek, see the [Windows preview benchmark](docs/windows-preview-benchmark.md).

## Edit text

Editable Markdown opens in **Preview** mode. Click the **Edit** or **Preview** icon, or press **Ctrl+E** to switch between formatted Markdown and its source. Click the text of other editable files to edit them. **Ctrl+Z** undoes and **Ctrl+Y** redoes changes until you close Preview. If the file changes on disk, Preview keeps your draft instead of overwriting the other changes.

File Explorer, the desktop, and the Better-Codex workspace tree use the same save modes for complete, writable UTF-8 files up to 160 KiB:

- **Autosave:** `.md`, `.markdown`, `.txt`, `.text`, `.rst`, `.adoc`, `.org`, `.log`, `.csv`, `.tsv`, extensionless `README` and `LICENSE`, `.json`, `.jsonc`, `.yaml`, `.yml`, `.toml`, `.ini`, `.gitignore`, `.gitattributes`, and `.env.example`. Structured configs with invalid syntax stay in the editor without being written to disk.
- **Ctrl+S only:** `.js`, `.ts`, `.py`, `.sh`, `.ps1`, `Dockerfile`, and `Makefile`. Closing the preview never saves a manual draft on your behalf.
- Other source files, actual `.env` variants, images, truncated previews, and redirected or hard-linked files are not editable. Files with mixed line endings stay read-only so Preview doesn't silently change their format. See [local memory measurements](docs/text-autosave.md).

## Build on Windows

1. Download [NSH 0.7.2 for Windows x64](https://github.com/longbridge/nsh/releases/tag/v0.7.2), verify its published SHA-256, and extract the distribution with both `bin` and `runtime`.
2. Install the Visual Studio C++ x64 Build Tools and a Windows 10 or 11 SDK (to compile the launcher, shortcut listener and media helper).
3. From this repository root, pass `nsh.exe` to the build script and choose a new output directory:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\Build-Preview.ps1 -NshExe 'C:\path\to\nsh\bin\nsh.exe' -OutputDir .\dist
```

This uses the official prebuilt Windows runtime and the Windows .NET Framework C# compiler bundled with the OS. No local Rust compilation, Node.js, or Better-Codex checkout is required. The build produces `BetterCodexPreview.zip` and an unpacked folder. The short-lived `PreviewMedia.exe` uses Windows imaging and media components; it does not require FFmpeg or an extra runtime on end-user machines. The viewer's executable name, app ID, and request protocol are retained for compatibility with existing hosts.

Preview source is [MIT-licensed](LICENSE). The archive includes notices for NSH's prebuilt runner (Apache-2.0) and the [bundled configuration parsers](docs/CONFIG-PARSER-LICENSES.txt).
