# Preview

An on-demand native Windows file-preview window for desktop apps. The first integration is [Better-Codex](https://github.com/MaxMiksa/better-codex): open its workspace tree, select a file, and press **Space**.

## Download

Download the [Windows x64 ZIP](https://github.com/MaxMiksa/preview/releases/latest/download/BetterCodexPreview.zip) and extract the whole `BetterCodexPreview` folder. In Better-Codex, set `workspaceTreePreviewPath` to the absolute path to `BetterCodexPreview.exe` and reload its enhancement controller. You can keep the same path when replacing an existing installation.

Preview displays static JPEG/PNG, UTF-8 text, and highlighted source. Press **Esc** to dismiss, or **Space** when not editing. The process exits after about five seconds of being hidden. This version is a companion app: it does not register a global shortcut, take over Explorer's preview, or open arbitrary files passed to the EXE. Other apps can integrate using the [host protocol](docs/host-protocol.md).

## Edit text

When the host supports editing, click the text of a small UTF-8 document to edit it. Changes, including **Ctrl+Z** (undo) and **Ctrl+Y** (redo), are saved to the original shortly after you stop typing. Undo history lasts until you close the preview. If the file changes on disk, Preview keeps your draft and refuses to overwrite the other changes.

Supported documents include Markdown (as source text), TXT, RST, AsciiDoc, Org, LOG, CSV and TSV, up to 160 KiB. Truncated previews, source code and images stay read-only. See [local memory measurements](docs/text-autosave.md).

## Build on Windows

1. Download [NSH 0.7.2 for Windows x64](https://github.com/longbridge/nsh/releases/tag/v0.7.2), verify its published SHA-256, and extract the distribution with both `bin` and `runtime`.
2. From this repository root, pass its `nsh.exe` to the build script and choose a new output directory:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\Build-Preview.ps1 -NshExe 'C:\path\to\nsh\bin\nsh.exe' -OutputDir .\dist
```

This uses the official prebuilt Windows runtime: no local Rust compilation, Node.js, or Better-Codex checkout is required. The build produces `BetterCodexPreview.zip` and an unpacked folder. The executable name, app ID, and request protocol are retained for compatibility with existing hosts.

Preview source is [MIT-licensed](LICENSE). The archive includes the license and notices for NSH's prebuilt runner (Apache-2.0).
