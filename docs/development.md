# Build & test on Windows

Use PowerShell from the repository root with Visual Studio C++ x64 Build Tools (C++20) and the Windows SDK. No separate UI runtime is required.

~~~powershell
.\scripts\Test-Native.ps1
.\scripts\Build-Native.ps1 -OutputDir dist\native -PackageZip
~~~

For the accelerated x64 build, run `.\scripts\Install-PreviewCodecs.ps1` once before testing and packaging. It checks out a pinned vcpkg revision under `dist\vcpkg` and installs static libraries there. The build and the Explorer trace probe use the same prefix (or the one set in `FLASHPEEK_CODECS`). Check for **Static preview codecs** in the log. The ZIP includes the dependency notices under `licenses/`. Without the prefix, the system build uses D2D for SVG and the built-in inflater; TAR.XZ and TAR.BZ2 previews only show container metadata. Do not mix those two builds in a performance series.

For large unrotated JPEG and RGB PNG images, a local Shell cache hit can provide a temporary overview. The same worker starts the full viewport decode while the UI presents the overview. The result is checked against the original file identity. Cache-only pixels cannot be copied or reused on reopen. Report first visible frame separately from stage-8 decode completion; the latter can overlap the first paint and does not measure final desktop presentation.

For a supplementary static-content check, start `BenchCapture --watch-body <exeName> <timeoutMs>` before sending Space. Compare the QPC timestamps `body90Qpc` and `body98Qpc` with the input timestamp, excluding missing markers and mismatched titles. This samples the desktop for about 400 ms after window detection and compares high-contrast interior points with each product’s own last frame. It does not establish equal fidelity, interaction readiness, or full image resolution. Keep these trials separate from the historical `--watch-exe` first-nonblank series.

The four test targets run sequentially in `dist/native-tests`. The portable [build](../scripts/Build-Native.ps1) produces `dist/native/FlashPeek-Native.zip` with FlashPeek.exe, FlashPeekWorker.exe, [START-HERE.txt](../windows/START-HERE.txt), LICENSE.txt, THIRD-PARTY-NOTICES.md and licenses/ICON-LICENSE.txt. Extract them together. Use `.\dist\native\FlashPeek.exe --resident` for the tray or pass a file path for a preview.

See the [architecture](architecture.md), [design specification](../DESIGN.md), [visual references](design/README.md) and [contribution checklist](../CONTRIBUTING.md).

## Where to make a change

| Area | Responsibility | Focused check: pass to `Build-Native.ps1` |
| --- | --- | --- |
| [core](../native/core) | File inspection, text, saving, IPC and shell selection | `-CoreTestsOnly` |
| [core](../native/core) and [worker](../native/worker) | Markdown, tables, archives, PDF and media | `-Phase2TestsOnly` |
| [core](../native/core) | SQLite, notebooks, graphs, Office and host protocol | `-Phase3TestsOnly` |
| [theme](../native/theme), [UI](../native/ui) and services | Tokens, layout, file watching, updates, RAW and fonts | `-Phase4TestsOnly` |

The UI owns the CLI, tray, window, input and renderers. Keep file and save rules shared across Explorer, CLI and [host requests](host-protocol.md). The worker runs on demand. Focused checks speed up iteration; run the full pair of commands above before submitting native changes.

## Optional fixtures

With Python 3.11 and FFmpeg, run `.\scripts\Generate-TestDataset.ps1` to generate local samples under the ignored `test-data/`. Use `-Clean` only to regenerate the dedicated dataset.

## Window focus acceptance

For changes to window presentation or dismissal, test the packaged app on a real Windows desktop. Visibility, Z order and request acknowledgement do not prove keyboard ownership.

1. Open folder A → subfolder B → file C with Enter. Repeat by double-clicking entries. The native viewer uses one HWND and a folder history. Check the foreground HWND and root keyboard-focus HWND at every step without clicking to restore focus.
2. In reading mode, Escape, Backspace or Space should return one level at a time, C → B → A, restoring the parent selection. Holding a key must not cascade. Verify Escape and Space dismiss the root.
3. Keep editing, search, dialog and media key meanings and unsaved-change protection. Switch to another app during launch and verify it keeps focus.
4. Cover cold and warm opens and independent `--new-window` previews. Closing one must not dismiss another. For any entry point that opens child windows (including Markdown links if enabled), also check A → B → C focus handoff, return focus, and closing the parent first without dismissing its child. Record what was actually tested on desktop; headless fixtures do not verify OS focus.
5. Open a large Markdown preview, check the opening width and height cap, enter full screen with Alt+Enter, then restore with the toolbar button. Verify the foreground and keyboard-focus HWNDs as well as the restored frame.

Install psutil, pywin32 and pywinauto. Run `python scripts/test-nested-window-focus.py <packaged FlashPeek.exe>` on an idle Windows desktop to check nested folders and the 80% opening cap, and focus across full-screen entry and restore. It creates only read-only test previews and checks actual Win32 foreground and keyboard focus without clicking the children.

Run `python scripts/test-content-zoom.py --run-desktop <packaged FlashPeek.exe>` on an idle Windows desktop to verify that the actual Markdown text grows, shrinks, and resets while Win32 window bounds and keyboard focus stay fixed. Requires Pillow as well as the desktop focus test dependencies.

## Appearance verification

Check that an unsaved edit survives a theme switch. Unit tests do not verify Windows message delivery, real pixels or the tray.

For a visual check of the packaged build on Windows:

1. Open a Markdown preview and switch the default app mode in **Settings → Personalization → Colors**. Verify the same window updates in both directions, including the title controls, links, editor selection, search, and keyboard focus. Repeat while the preview is hidden in the tray, then reopen it.
2. Spot-check a PDF, an Office file, a transparent image, and a video in each mode. The controls and surrounding matte should switch; the document, picture and video pixels should not. Check top-bar contrast with both bright and dark content.
3. In Windows' **Custom** color mode, choose opposite app and Windows modes. The preview should match the app mode, and the tray icon and freshly opened tray menu should match the Windows mode.

## Native design tokens and layout

Edit [design-tokens.json](../native/theme/design-tokens.json) to change the native theme. Dimensions are in DIPs; font line heights measured by Windows still use the active font metrics. Palette colors use `#RRGGBB` or `#RRGGBBAA`; the last two digits hold glass opacity when present. Run `.\scripts\Generate-DesignTokens.ps1` explicitly before testing; CI checks for drift. Commit the regenerated header with the JSON; don't edit the header by hand.

The preview uses the compiled defaults unless you opt into a UTF-8 override file. For example, `{"metrics":{"topBarHeight":52},"light":{"accent":"#005FB8"}}` leaves all other tokens at their defaults. Save the file to apply changes without reopening the preview; invalid edits leave the last valid theme in place. All three floating toolbars share the pill metrics; audio and video add a separate timeline band.

[LayoutPixels](../native/core/YogaLayout.cpp) handles pixel rounding without an external layout engine. The toolbar, pills, cards, and rails cache pixel-aligned rectangles and compute a fresh layout only when its inputs change. Run `.\scripts\Build-Native.ps1 -Phase4TestsOnly` to verify token loading and layout behavior.

### Developer preview and mockup comparison

~~~powershell
.\scripts\Build-Native.ps1 -EnableDevPreview -OutputDir dist\native-dev
.\dist\native-dev\FlashPeek.exe --dev-tokens .\theme-overrides.json --mockup .\reference.png --mockup-alpha 45 .\README.md
.\scripts\Compare-Mockup.ps1 -ExePath .\dist\native-dev\FlashPeek.exe -FixturePath .\README.md -MockupPath .\reference.png -OutputPath .\comparison.png
~~~

Explicit paths take precedence over `FLASHPEEK_DEV_TOKENS` and `FLASHPEEK_MOCKUP`. Developer CLI previews open in their own window rather than changing a running tray process. A tray started with those environment variables applies them when it opens its first preview; without opt-in there is no token file access, token watcher, or mockup decoder.

With a mockup loaded, **Ctrl+Alt+M** toggles it, **Ctrl+Alt+[** and **Ctrl+Alt+]** adjust opacity, and **Ctrl+Alt+D** toggles split view. The mockup applies to the rendered client surface, not separate native child surfaces such as active video playback. The comparison script captures a fresh read-only preview at 1180×760 pixels by default, ignores the mockup environment variable for that capture, and reports mean absolute RGB error plus the percentage of pixels with all three channels within 12 levels.

## CI, performance and releases

- [CI](../.github/workflows/ci.yml) and [release](../.github/workflows/release.yml) check generated tokens, run the same test entry point and build the portable ZIP. For a release, match the tag `v<version>` to `FLASHPEEK_NATIVE_VERSION` in [main.cpp](../native/ui/main.cpp).
- [Benchmarks](windows-preview-benchmark.md) are manual. Follow the [trigger rules](../scripts/benchmark/AGENTS.md). For Smart mode report cold background idle memory and warm open latency after Explorer prewarming.

## Checking public content

Stage the intended files and run `python scripts/check-public.py`. It checks the Git index, not unstaged edits, for local artifacts, workstation paths, relative document links and benchmark products. Optionally put one literal term per line in the local file reported by `git rev-parse --git-path info/flashpeek-private-terms`. The shared CI check does not have your local list. Review screenshots and the staged diff manually; this is not a secret scanner.

## Windows application icon

The release build links `windows/PreviewIcon.rc` into FlashPeek.exe. Resource 1 is the default Eye Scan icon for Explorer, preview windows and dark taskbars. Resource 2 is the same glyph for light taskbars. Regenerate both with `scripts/Build-PreviewIcons.ps1`.
