# Preview

An on-demand native Windows file-preview window for desktop apps. The first integration is [Better-Codex](https://github.com/MaxMiksa/better-codex): open its workspace tree, select a file, and press **Space**.

## Download

Download the [Windows x64 ZIP](https://github.com/MaxMiksa/preview/releases/latest/download/BetterCodexPreview.zip) and extract the whole `BetterCodexPreview` folder. In Better-Codex, set `workspaceTreePreviewPath` to the absolute path to `BetterCodexPreview.exe` and reload its enhancement controller.

To update an existing installation, close Preview, wait for the process to exit, and replace the entire contents of the installation folder, including the `nsh` subfolder. Replacing just the EXE leaves the old renderer in place. If the EXE path stays the same, Better-Codex does not need to reload.

Preview displays rendered Markdown (`.md`, `.markdown`), static JPEG/PNG, UTF-8 text, and highlighted source. Markdown headings, lists, tables, and code blocks are formatted in place. Images show their alt text instead of loading, and only HTTP(S) links can open in the browser. Use **Open** in the toolbar to view the original file.

Press **Esc** to dismiss, or **Space** when not editing. The process exits after about five seconds of being hidden. Preview is a companion app: it does not register a global shortcut, take over Explorer's preview, or open arbitrary files passed to the EXE. Other apps can integrate using the [host protocol](docs/host-protocol.md).

## Edit text

Editable Markdown opens in **Preview** mode. Use **Preview / Edit** in the toolbar or press **Ctrl+E** to switch between formatted Markdown and its source. Click the text of other editable files to edit them. **Ctrl+Z** undoes and **Ctrl+Y** redoes changes until you close Preview. If the file changes on disk, Preview keeps your draft instead of overwriting the other changes.

Better-Codex supports two save modes for complete, writable UTF-8 files up to 160 KiB:

- **Autosave:** Markdown, TXT, RST, AsciiDoc, Org, LOG, CSV, TSV, extensionless README and LICENSE, JSON, JSONC, YAML, TOML, INI, `.gitignore`, `.gitattributes`, and `.env.example`. Structured configs with invalid syntax stay in the editor without being written to disk.
- **Ctrl+S only:** `.js`, `.ts`, `.py`, `.sh`, `.ps1`, `Dockerfile`, and `Makefile`. Closing the preview never saves a manual draft on your behalf.
- Other source files, actual `.env` variants, images, and truncated previews are not editable. See [local memory measurements](docs/text-autosave.md).

## Build on Windows

1. Download [NSH 0.7.2 for Windows x64](https://github.com/longbridge/nsh/releases/tag/v0.7.2), verify its published SHA-256, and extract the distribution with both `bin` and `runtime`.
2. From this repository root, pass its `nsh.exe` to the build script and choose a new output directory:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\Build-Preview.ps1 -NshExe 'C:\path\to\nsh\bin\nsh.exe' -OutputDir .\dist
```

This uses the official prebuilt Windows runtime: no local Rust compilation, Node.js, or Better-Codex checkout is required. The build produces `BetterCodexPreview.zip` and an unpacked folder. The executable name, app ID, and request protocol are retained for compatibility with existing hosts.

Preview source is [MIT-licensed](LICENSE). The archive includes the license and notices for NSH's prebuilt runner (Apache-2.0).
