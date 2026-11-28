# Preview performance on Windows

Preview bounds the input and the work needed to display it. Text remains limited to a 160 KiB source prefix. Requests that become stale during lookup or reading are dropped before more work is done; the viewer does not prefetch neighboring files or start a background renderer.

Large Markdown documents are parsed once per preview mount, including forward references and footnotes. Only sections near the viewport are drawn, using the same native renderer as small documents. A section never splits a table, list, or code block; a document dominated by a single complex block does not get the same benefit.

## Local measurements

On one Windows machine, both builds used the official NSH 0.7.2 runner. The test Markdown contained 980 heading/paragraph pairs, within the host's text and line limits. Latency was measured from launching the executable with an already staged request to the ready marker, not from pressing Space in the host. Fresh-process values are medians of five interleaved runs; the reuse numbers are an example from one sequence.

- **Fresh process, long Markdown:** 393 → 312 ms to ready; 161 → 79 MiB of private memory after rendering; sampled peak 161 → 86 MiB.
- **Long Markdown in an existing process:** 203 → 111 ms to ready. After switching back to small text, private memory was 129 → 83 MiB.
- **Fresh process, small text:** about 79 MiB with either build; no consistent speed improvement. A separately built, smaller NSH runner did not materially improve startup in this test, so the official prebuilt runner remains in use.

## Where to optimize next

- **Large text and source:** keep reading a bounded prefix, and put a separate budget on long lines and syntax highlighting. [QuickLook limits its text read and highlighting](https://github.com/QL-Win/QuickLook/blob/fb862ee7080ad9f2dc6ade4354105cc3859544e2/QuickLook.Plugin/QuickLook.Plugin.TextViewer/TextViewerPanel.cs#L331-L405), while [VS Code gates tokenization by size and line count](https://github.com/microsoft/vscode/blob/aa8b6108589ac94b357e919d633f885c0fb12375/src/vs/editor/common/model/textModel.ts#L337-L348).
- **Static images:** NSH already targets display dimensions. The next step is to measure decode peaks separately for JPEG and PNG and bound retained CPU/GPU images by bytes, not just file count. [QuickLook shows a size-targeted image first](https://github.com/QL-Win/QuickLook/blob/fb862ee7080ad9f2dc6ade4354105cc3859544e2/QuickLook.Plugin/QuickLook.Plugin.ImageViewer/AnimatedImage/AnimatedImage.cs#L114-L153). [WIC can scale during decode when the codec supports it](https://learn.microsoft.com/en-us/windows/win32/wic/-wic-imp-iwicbitmapsourcetransform); a smaller output does not guarantee a proportionally lower decode peak.
- **Rapid switching:** keep only the newest pending load, cancel work that can be stopped, and release the old content as soon as it is no longer displayed. [PowerToys Peek cancels the previous load and disposes its previewer](https://github.com/microsoft/PowerToys/blob/abe9f4ebc6535ea71cf13c20c3ffba59f1505530/src/modules/peek/Peek.FilePreviewer/FilePreview.xaml.cs#L235-L268). Measure from the host shortcut before changing the viewer's idle lifetime.
- **Video is not supported.** Start with a poster frame, not playback, once the host can supply an authorized seekable source. Use [Media Foundation's asynchronous Source Reader](https://learn.microsoft.com/en-us/windows/win32/medfound/using-the-source-reader-in-asynchronous-mode) rather than copying the entire video or guessing from a fixed byte prefix.
