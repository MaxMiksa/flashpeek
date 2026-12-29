# Native architecture

## From selection to pixels

1. [The tray and CLI](../native/ui/main.cpp) receive an Explorer or desktop gesture, a path, a clipboard request or a staged host request. A CLI client normally tries the resident [named pipe](../native/core/IpcChannel.cpp); an independent preview owns its own window. Local HTML may be handed to the browser before preview dispatch.
2. [PreviewWindow](../native/ui/PreviewWindow.cpp) checks draft state before changing documents. [FileInspector](../native/core/FileInspector.cpp) determines local file identity, type, size, encoding and save eligibility. [HostProtocolV1](../native/core/HostProtocolV1.cpp) validates staged requests instead. Snapshot data never authorizes edits to an original.
3. The [document pipeline](../native/ui/DocumentPipeline.h) prepares content; renderers under [native/ui](../native/ui) lay out what the viewport needs. Keep work for a previous selection from replacing newer content. The [worker client](../native/worker/WorkerClient.cpp) launches [FlashPeekWorker](../native/worker/WorkerMain.cpp) on demand for delegated work. Not all parsers run there.
4. [SourceWatcher](../native/core/SourceWatcher.cpp) signals external changes. A clean view can refresh. A draft pauses write-back on conflict; saves recheck file identity. See [save rules](text-autosave.md) before adding an editable type.

## Process and resource boundaries

Smart mode keeps a cold listener and warms viewer resources as Explorer comes forward. It does not allocate a window per candidate. Separate the first visible frame, readable content, and full decode when investigating regressions. See [budgets and caching](preview-performance.md) and [desktop measurement](unified-preview-v1.md).

The worker uses a Windows Job with process, memory and UI limits. A restricted-token launch can fall back to a normal-token launch under the Job. Do not assume the whole viewer runs in a sandbox. Keep input limits and validation at each boundary.

## Where to contribute

For a new format, define a bounded model and fallback state, add a renderer, and check local paths, read-only snapshots and switching away from a draft. Update both format tables. For a host integration use the [generic protocol](host-protocol.md), not product-specific branches. See [build and test](development.md) and the [design specification](../DESIGN.md).
