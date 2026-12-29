# Preview performance on Windows

FlashPeek uses a native C++20 viewer and an on-demand worker. In **Smart mode**, background idle memory means cold standby with just the tray listener. Open latency means a warm open after File Explorer has come to the foreground. Prewarming prepares the viewer, not a window for each neighboring file.

## Reading the numbers

Use the [Preview v1.1 method](unified-preview-v1.md) and [published results](benchmarks/preview-v1/current.csv). A result belongs to the build and environment recorded in the method, not necessarily the latest release.

- **Desktop vs. internal time:** DXGI measures a desktop presentation, not the viewer's internal ready signal. A visible video poster does not establish playback readiness.
- **Memory:** A process-tree private-memory sample while a preview is open is not a peak, a working set, or the amount of RAM released on close.

## How the native viewer limits work

- **Text and code:** Read up to 160 KiB at a time. Larger text files offer head, tail, and adjacent chunks. Highlighting has a separate budget of 65,536 UTF-16 units and 1,500 lines. See [editing limits](text-autosave.md).
- **Markdown and Office:** Prepare document models off the UI thread where applicable. Reuse layout measurements, limit painting to visible content, and cancel superseded work rather than applying it to the next file.
- **Folders, archives, and databases:** Limit the initial listing to 500 entries. Folder totals can update separately. SQLite reads the selected table with row and column limits. A hosted snapshot does not fetch additional parts.
- **Images, PDF, and media:** Size raster work to the display target, render PDF pages on demand, and keep preview covers distinct from video playback. The viewer can reuse eligible content on reopen and evict idle caches.

Implementation: [document pipeline](../native/ui/DocumentPipeline.h) · [render budgets](../native/ui/RenderBudget.h) · [preview lifecycle](../native/ui/PreviewWindow.cpp) · [Smart mode](../native/ui/main.cpp).
