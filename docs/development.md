# Build & Test on Windows

## Prerequisites

1. Download [NSH 0.7.2 for Windows x64](https://github.com/longbridge/nsh/releases/tag/v0.7.2), verify its published SHA-256 checksum, and extract the distribution containing both `bin` and `runtime`.
2. Install the Visual Studio C++ x64 Build Tools and a Windows 10 or 11 SDK (used to compile the launcher, shortcut listener, and media helper).

## Run tests and build

Run from the repository root:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\Test-Preview.ps1 -NshExe 'C:\path\to\nsh\bin\nsh.exe'
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\Build-Preview.ps1 -NshExe 'C:\path\to\nsh\bin\nsh.exe' -OutputDir .\dist
```

This uses the official prebuilt Windows runtime and the Windows .NET Framework C# compiler bundled with the OS — no local Rust compilation or third-party runtime is required. The build produces:

- `FlashPeek.zip` (portable archive)
- `FlashPeek/` (unpacked application folder)
- `FlashPeek.iss` (and `FlashPeek-Setup.exe` when Inno Setup `ISCC.exe` is installed)

### Optional: custom-cache resident runner

Requires the MSVC Rust toolchain:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\windows\launch\Build-ResidentPreview.ps1 -NshExe 'C:\path\to\nsh\bin\nsh.exe' -OutputDir .\dist\resident -BuildDir .\.validation-runtime\resident-build
```

## Generate the multi-format test dataset

To generate the local git-ignored `test-data/` suite with small/medium/large samples across all supported formats and edge cases:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\Generate-TestDataset.ps1 -Clean
```

## Related docs

- [Host Protocol](host-protocol.md)
- [Performance & Loading Strategy](preview-performance.md)
- [Windows Preview Benchmark](windows-preview-benchmark.md)
- [Competitor Comparison](competitor-comparison.md)
- [Text Autosave & Memory Measurements](text-autosave.md)

## GitHub Actions checks

[FlashPeek CI](../.github/workflows/ci.yml) runs on pull requests and pushes to `main`, and can be started manually.

- **Preview logic and headless UI:** Node 24 runs the logic regressions without the full Windows fixture dataset. NSH runs the Markdown outline and Office component tests with its headless runner.
- **Windows native tests and portable package:** the existing test/build entry points check TypeScript, native helpers and backend behavior, then build and validate the Windows package, packaged CLI protocol and installer payload. CI uses the Windows Server 2022 image with Visual Studio 2022 because the C++17 Windows SDK projection still uses an experimental coroutine header rejected by newer MSVC versions. GitHub Actions keeps the verified portable ZIP for five days, ready for optional manual testing.

Both jobs verify the pinned NSH SDK's checksum. CI does not publish a release, sign an installer, test a real Explorer desktop or simulate a full installer upgrade. Validate those separately before a release; the headless CLI probe substitutes a test runner and does not open the GUI.
