# Build & Test on Windows

## Prerequisites

1. Download [NSH 0.9.0 for Windows x64](https://github.com/longbridge/nsh/releases/tag/v0.9.0), verify its published SHA-256 checksum, and extract the distribution containing both `bin` and `runtime`.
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

## Window focus acceptance

For changes to window presentation or dismissal, test the packaged app on a real Windows desktop. Visibility, Z order and request acknowledgement do not prove keyboard ownership.

1. Open folder A → subfolder B → file C; repeat with Markdown links A → B → C. Never click a newly opened window just to give it focus. Check both the foreground HWND and the root of the keyboard-focus HWND after each open and return.
2. In reading mode, Escape, Backspace or Space should dismiss exactly one level per press. Check C → B → A without losing scroll position or reopening the clicked row. Holding a key must not cascade.
3. Keep editing, search, dialog and media key meanings and unsaved-change protection. Switch to another app during launch and verify it keeps focus. Close the parent first and verify the child survives and never activates a different preview on its behalf.
4. Cover cold and warm opens, and separate comparison windows. Record what was actually tested on desktop; headless fixtures do not verify OS focus.
5. Open a large Markdown preview, check the opening width and height cap, enter full screen with Alt+Enter, then restore with the toolbar button. Verify the foreground and keyboard-focus HWNDs as well as the restored frame.

Run `python scripts/test-nested-window-focus.py <packaged FlashPeek.exe>` on an idle Windows desktop to check the three-level keyboard routes, the 80% opening cap, and focus across full-screen entry and restore. It creates only read-only test previews and checks actual Win32 foreground and keyboard focus without clicking the children.

Run `python scripts/test-content-zoom.py --run-desktop <packaged FlashPeek.exe>` on an idle Windows desktop to verify that the actual Markdown text grows, shrinks, and resets while Win32 window bounds and keyboard focus stay fixed. Requires Pillow as well as the desktop focus test dependencies.

## Appearance verification

Headless tests cover both starting appearances and switching an already-open preview without losing an edit. They do not test Windows message delivery, real pixels, or the tray.

For a visual check of the packaged build on Windows:

1. Open a Markdown preview and switch the default app mode in **Settings → Personalization → Colors**. Verify the same window updates in both directions, including the title controls, links, editor selection, search, and keyboard focus. Repeat while the preview is hidden in the tray, then reopen it. Check the standard package and, if shipped, the optional resident runner after its handoff.
2. Spot-check a PDF, an Office file, a transparent image, and a video in each mode. The controls and surrounding matte should switch; the document, picture and video pixels should not. Check the auto-hidden title bar over both bright and dark content.
3. In Windows' **Custom** color mode, choose opposite app and Windows modes. The preview should match the app mode, and the tray icon and freshly opened tray menu should match the Windows mode.

## Native design tokens and layout

Edit [design-tokens.json](../native/theme/design-tokens.json) to change the v7 theme. Dimensions are in DIPs; font line heights measured by Windows still use the active font metrics. Palette colors use `#RRGGBB` or `#RRGGBBAA`; the last two digits hold glass opacity when present. The native build runs `scripts/Generate-DesignTokens.ps1` automatically. Commit the regenerated header with the JSON; don't edit the header by hand.

The preview uses the compiled defaults unless you opt into a UTF-8 override file. For example, `{"metrics":{"topBarHeight":52},"light":{"accent":"#005FB8"}}` leaves all other tokens at their defaults. Save the file to apply changes without reopening the preview; invalid edits leave the last valid theme in place. All three floating toolbars share the pill metrics; audio and video add a separate timeline band.

The native build uses [vendored Yoga 3.2.2](../native/third_party/yoga), with separate LTCG and test caches in `dist/.cache/yoga/`. The toolbar, pills, cards, and rails cache pixel-aligned rectangles and compute a fresh layout only when its inputs change. Run `.\scripts\Build-Native.ps1 -Phase4TestsOnly` to verify token loading and layout behavior.

### Developer preview and mockup comparison

~~~powershell
.\dist\native-v8\FlashPeek.exe --dev-tokens .\theme-overrides.json --mockup .\reference.png --mockup-alpha 45 .\README.md
.\scripts\Compare-Mockup.ps1 -ExePath .\dist\native-v8\FlashPeek.exe -FixturePath .\README.md -MockupPath .\reference.png -OutputPath .\comparison.png
~~~

Explicit paths take precedence over `FLASHPEEK_DEV_TOKENS` and `FLASHPEEK_MOCKUP`. Developer CLI previews open in their own window rather than changing a running tray process. A tray started with those environment variables applies them when it opens its first preview; without opt-in there is no token file access, token watcher, or mockup decoder.

With a mockup loaded, **Ctrl+Alt+M** toggles it, **Ctrl+Alt+[** and **Ctrl+Alt+]** adjust opacity, and **Ctrl+Alt+D** toggles split view. The mockup applies to the rendered client surface, not separate native child surfaces such as active video playback. The comparison script captures a fresh read-only preview at 1180×760 pixels by default, ignores the mockup environment variable for that capture, and reports mean absolute RGB error plus the percentage of pixels with all three channels within 12 levels.

## Related docs

- [Host Protocol](host-protocol.md)
- [Performance & Loading Strategy](preview-performance.md)
- [Windows Preview Benchmark](windows-preview-benchmark.md)
- [Competitor Comparison](competitor-comparison.md)
- [Text Autosave & Memory Measurements](text-autosave.md)

## GitHub Actions checks

[FlashPeek CI](../.github/workflows/ci.yml) runs on pull requests and pushes to `main`, and can be started manually.

- **Preview logic and headless UI:** Node 24 runs the logic regressions without the full Windows fixture dataset. NSH runs the Markdown outline and Office component tests with its headless runner.
- **Windows native tests and portable package:** the existing test/build entry points check TypeScript, native helpers and backend behavior, then build and validate the Windows package, packaged CLI protocol and installer payload. GitHub Actions keeps the verified portable ZIP for five days, ready for optional manual testing.

The native media helper uses C++20 for C++/WinRT coroutines; other native helpers keep C++17. Both jobs verify the pinned NSH SDK's checksum. CI does not publish a release, sign an installer, test a real Explorer desktop or simulate a full installer upgrade. Validate those separately before a release; the headless CLI probe substitutes a test runner and does not open the GUI.

## Publishing an installed update

Set the version in [app/nsh.json](../app/nsh.json) before tagging the release as `v<version>`. The [release workflow](../.github/workflows/release.yml) checks the tag against the installer manifest and attaches the ZIP, installer, update feed and checksums to a draft. Publish the verified draft as the latest stable release to make it discoverable to installed clients. Portable installations remain manual.

## Windows application icon

The release build links `windows/PreviewIcon.rc` into FlashPeek.exe. Resource 1 is the default Eye Scan icon for Explorer, preview windows and dark taskbars. Resource 2 is the same glyph for light taskbars. Regenerate both with `scripts/Build-PreviewIcons.ps1`.
