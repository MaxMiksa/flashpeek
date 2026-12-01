# Host protocol v1

FlashPeek is a separate process. The host selects and validates original files or folders and handles requests to open, locate, or save them. FlashPeek receives only bounded staging copies; it does not need permission to read or write the host's workspace or to execute files.

## Deliver a preview

Create a random UUID directory under `%APPDATA%\dev.flashpeek.windows\requests`. Write a UTF-8 JSON file named `request.previewreq` there. Complete all writes before launching `FlashPeek.exe` in response to the user's gesture, passing the request's absolute path as its only argument. Use this entry point, not its internal runner: it hands keyboard focus to the preview and stops trying if the user switches windows. The same command forwards a second request to a running instance. All request paths and marker files are local.

Common fields: `name` (display name, at most 255 characters), `size` (original byte count), `openable` (show Open rather than Locate), and `zh` (use Simplified Chinese instead of English for labels). Send exactly one content form:

- **Text & Markdown**: Include `body` (UTF-8 text, at most 160 KiB of source), `ext` (language hint), and `truncated` (whether a prefix was shown). Omit `image`. An `ext` of `md` or `markdown`, or a matching filename suffix, enables formatted preview. Inline HTML is shown as text and embedded images show alt text without loading. HTTP(S) links open in the browser only when clicked. Local file links require the optional host-mediated child window operation below; the viewer never opens a local path itself.
- **Graphviz (read-only)**: For a `.dot` or `.gv` filename, send plain `body`, original byte `size`, and `truncated`. Limit both input and staged UTF-8 text to 64 KiB; set `truncated: true` for a prefix. Omit edit/save fields, images, layout data and commands. The viewer computes the summary locally, even if a different language hint was supplied. Flat graphs support up to 1,500 lines, 256 nodes and 512 edge occurrences. Attributes are inert. Unsupported syntax (including subgraphs and HTML labels) falls back to read-only source; exceeding a limit shows only a source excerpt.
- **Office documents (read-only)**: For `.docx`, `.xlsx`, or `.pptx`, send `{ body, bodyFormat: "office-markdown", truncated }` within 160 KiB and omit `editable` and `saveMode`. Extracted text is escaped before adding Markdown structure; images, HTML, and links remain inert. Use a `notice` with `office-legacy`, `office-protected`, `invalid-office`, `office-limit`, or `timeout` when unavailable.
- **SQLite databases (read-only)**: For `.sqlite`, `.sqlite3`, and `.db`, stage the [table directory and first table](#sqlite-tables), not the database itself.
- **Jupyter Notebooks (read-only)**: For `.ipynb`, send `notebook: true` and stage the complete, unchanged UTF-8 v4 JSON as `notebook.json` in the UUID directory. Its byte length must match `size`. Above 4 MiB send `notice: { kind: "limit", code: "notebook-limit" }` instead. Do not supply paths, edit/save capabilities, or pre-rendered HTML. A complete small Notebook in the ordinary read-only `body` form uses the same parser.
- **Static images**: For JPEG (up to 32 MiB / 50 MP), PNG, WebP, BMP, first-frame GIF, ICO, or TIFF (up to 32 MiB / 12 MP), include `image` (a staged basename matching `image-<64 lowercase hex digits>.jpg` or `.png`), `width`, and `height` in pixels. Stage the image directly in the request namespace directory, not inside the UUID directory. If downscaled, keep `width` and `height` as original display dimensions and add `imageWidth` and `imageHeight` for staged pixels.
- **Multi-page PDF**: Render page 1 to a bounded static image (up to 32 MiB / 50 MP DIPs), include `image`, `width`, `height`, `imageWidth`, `imageHeight`, positive integer `pageCount`, and 1-based `page` (starting at `1`). Without `page`, the viewer keeps a single-page still preview. See [PDF paging](#pdf-paging) below.
- **Local audio & video playback**: Include `media: { kind: "audio" | "video", asset, durationMs, width, height }`, staging exactly `size` bytes (16 bytes to 128 MiB) inside the UUID directory under allowlisted basename `media.<ext>` (`mp3`, `wav`, `m4a`, `flac`, `ogg`, `aac`, `wma`, `mp4`, `m4v`, `mov`, `webm`, `mkv`). Dimensions are zero for audio and at most 2,048 per side / 3 MP for video. Playback starts paused and is fully managed by the viewer. If playback is unavailable, fall back to a `poster: true` image or a `media-failed` notice.
- **Folder & archive overview (read-only)**: Include `overview: { kind, files, folders, total, bytes, packedBytes, compression, truncated, timedOut, listLimited, skipped, entries }` where `kind` is `"folder"`, `"zip"`, `"rar"`, or `"7z"`. Folders scan up to 5,000 items within a deadline without following links/junctions. Archive overviews include up to 500 rows initially from metadata only; see [archive paging](#optional-archive-paging) for larger catalogs. Each entry is `{ name, directory, encrypted, size, packed, modified }`.
- **Status notice**: For an unsupported, oversized, or unreadable item, omit content payloads and include `notice: { kind, code? }`, where `kind` is `"unsupported"`, `"limit"`, or `"failed"`, and optional `code` refines the localized message (for example `"too-large"`, `"too-many-pixels"`, `"invalid-text"`, `"invalid-image"`, `"media-failed"`, `"invalid-zip"`, `"zip-limit"`, `"archive-encrypted"`, `"invalid-archive"`, `"archive-unavailable"`, `"archive-limit"`, `"office-legacy"`, `"office-protected"`, `"invalid-office"`, `"office-limit"`, `"timeout"`, or `"cloud-only"`).

Do not put original file paths or executable commands in the request. Reusing a staged basename for identical bytes enables decoding cache hits; do not reuse a basename for different bytes. Use lowercase UUIDs. The public namespace is `requests/<UUID>/`; leave `requests/windows/` and `requests/cli/` to the bundled brokers.

The Notebook reader keeps the first 200 cells, at most 16 outputs per cell (192 per file), and 8,192 UTF-16 units / 128 lines per text field (128 Ki units per file). Only saved plain text, streams, error names/messages and embedded static PNG/JPEG are eligible. Encoded images are capped at 512 KiB each, 1 MiB total, 2,048 pixels per side, 3 MP each and 6 MP total. Markdown images and links stay inert; widgets, HTML, JavaScript and SVG outputs are ignored. Malformed or non-v4 JSON displays a read-only notice. Deep or structurally excessive JSON is refused before parsing.

### Optional child preview windows

Advertise `childWindow: "markdown"` or `"folder"` only if the host can reauthorize a clicked target against its own source. Watch the parent session for the atomic `child-open.json` command. A Markdown command contains a positive increasing `revision` and the original link destination as `href`. A folder command contains `revision`, the zero-based catalog `index`, and the displayed `name`, not a path. Treat selectors as untrusted.

Verify the source snapshot, resolve only authorized local items, inherit any read-only restriction, and stage a new request for `--new-window`. The bundled host confines Markdown file targets to the source directory tree and declines redirected or online-only targets. Do not shell-execute targets, replace the parent request, or keep the child dependent on the parent window. Atomically write `child-open-result.json` with the same `revision` and `status: "opened" | "failed"`. The bundled host also returns the independent runner’s numeric `runnerPid` so the initiating viewer can hand off keyboard focus. It never substitutes a PID for file authorization. A host without this capability keeps the previous behavior.

### SQLite tables

Check the 16-byte `SQLite format 3\0` signature before extracting data. An unrelated `.db` uses the normal unsupported-file notice. For a damaged or locked SQLite source, use `notice: { kind: "failed", code: "sqlite-unavailable" }`. Open the database read-only; never load extensions, recover or modify the source, or accept SQL from the viewer. List ordinary tables by name, excluding internal, virtual, and shadow tables and views.

- Send `sqlite: { tables, tablesLimited, first }`, with up to 128 plain-text table names (120 UTF-16 code units each) and a Boolean `tablesLimited`. Set `first` to the table for index 0, or `null` only if the list is empty. Omit edit and save capabilities.
- A table is `{ columns, rows, rowsLimited, columnsLimited }`. Include 1–16 columns with `{ name, type }` (plain text, at most 120 UTF-16 code units each; `type` can be empty), and up to 200 rows with one cell per column. Use strings (up to 96 UTF-16 code units) for text and numbers, `null` for SQL NULL, and a nonnegative safe integer for BLOB **byte count** only. Clip long text with an ellipsis and set the corresponding limit flag when omitting rows or columns.
- A top-level snapshot listing multiple tables **requires** `sessionParts: { version: 1, session: "<request UUID>", generation: 1, kind: "sqlite" }`. If the host cannot serve subsequent tables, list only the first one and set `tablesLimited: true` when others were omitted. Do not embed a SQLite payload in an archive-entry preview.
- Watch `part-sqlite-table.json` for `{ session, generation, operation: "sqlite-table", revision, index }`. Accept only the active session and generation, increasing revisions and a valid zero-based table index; `-1` cancels pending work without requiring a reply. Check that the source still matches the first snapshot before reading. Atomically replace `part-sqlite-table-result.json` with the same five fields, `status: "ok" | "failed" | "cancelled"`, and `value` (a table on success, otherwise `null`), within 768 KiB. Never accept paths, table names, or SQL in commands.

### Optional parallel media preparation

For the complete package that ships `FlashPeekRequestHost.exe`, a host can start the viewer while decoding a large image or video asset. In the UUID directory, create an empty `preparing` marker, then a zero-byte `request.previewreq`, and launch normally. Keep the window hidden until the complete request is available. Once the asset is staged and the selection has been reauthorized, write the final JSON to `request.tmp` and atomically replace `request.previewreq` in the same directory. If preparation fails while the request is still current, publish a final `notice` payload via the same atomic replace. On cancellation, write a `cancelled` marker beside `request.previewreq` before cleaning up so the waiting viewer exits immediately.

## Handle replies

Preview creates marker files beside the request:

- `ready`: The preview accepted and rendered the request (including status notices). Contains `dismiss-v1` when keyboard fallback is supported.
- `presented`: The window has been shown for this request.
- `failed`: The viewer rejected a malformed request or could not load the staged asset.
- `open`: The user requested Open, or Locate with legacy metadata that omits `locatable`. Reauthorize the original host selection before acting; this marker grants no authority by itself.
- `locate`: The user requested Locate with `locatable: true`. Reauthorize the selection, then reveal it in its folder without executing the file.
- `closed`: The request was dismissed, replaced, or skipped in favor of a newer request.
- `recycle`: The runner is exiting to release decoded images and may contain the exiting PID. Wait for that process to exit before resending.
- `blocked`: The runner declined this replacement while the visible editor has unsaved changes.

Host-written control marker:

- `cancelled`: Written by the host when an in-flight `preparing` request is superseded or abandoned.

The host owns cleanup. Keep staged assets available while displayed, remove completed requests and unused assets on close or replacement, and prune abandoned copies on later use. The bundled Explorer listener and CLI use isolated `requests/windows` and `requests/cli` namespaces so host cleanup never interferes across entry points.

Treat Open and Locate as user-initiated foreground actions, not requests for permanent always-on-top windows. The bundled hosts receive a one-time Windows focus handoff before the preview hides; external hosts own their activation behavior and should respect subsequent user input and Windows foreground rules.

## PDF paging

1. When `page` and `pageCount > 1` are present, the viewer atomically renames `pdf-page.tmp` to `pdf-page.json` containing `{ revision, page }` (at most one outstanding command).
2. The host validates the revision, page bounds, and unchanged original file identity, stages the rendered `image-<64 hex>.png` or `.jpg` in its request namespace, and atomically replaces `pdf-page-result.json` via `pdf-page-result.tmp` with `{ revision, status: "ok", page, pageCount, image, width, height, imageWidth, imageHeight }` (or `{ revision, status: "invalid" | "failed" }`).
3. Keep the current and previous page images live until the viewer adopts the new snapshot, then clean up command, result, and temporary files with the request.

### Optional PDF text extraction

Hosts that support text extraction for text-based PDFs (no OCR for image-only/scanned PDFs) can set `pdfText: true` alongside `page` and `pageCount` in `request.previewreq`.

1. On demand, the viewer atomically renames `pdf-text.tmp` to `pdf-text.json` containing UTF-8 JSON `{ revision }` (at most 256 bytes, strictly increasing integer `revision` in `1..9007199254740991`; at most one in-flight request plus one queued retry when the previous command file has been taken, with separate 2.8 s queue and reply wait budgets).
2. The host validates the active selection and unchanged original file identity, runs bounded extraction (e.g. 1.8 s worker budget; viewer waits up to 2.8 s for a reply after publishing the command), and atomically publishes `pdf-text-result.json` via `pdf-text-result.tmp` (UTF-8 JSON up to 96 KiB).
3. Reply payloads:
   - `{ revision, status: "ok" | "truncated", text }`: Extracted text (at most 16,000 UTF-16 code units).
   - `{ revision, status: "empty" | "failed" | "timeout" | "invalid" }`: `empty` when no extractable text exists, `failed` on extraction failure or changed source file, `timeout` on extraction timeout, and `invalid` when a valid `revision` carries invalid fields. Stale or unrecognizable revisions are ignored without replying.
4. On close or cancellation, the host stops publishing results, cancels in-flight extraction, and retries cleanup of command, result, and temporary files after worker handles are released.

## Optional archive paging

For a top-level archive with 500 initial entries, `listLimited: true`, `total > 500`, and `timedOut: false`, a host can offer `sessionParts: { version: 1, session: "<request UUID>", generation: 1, kind: "archive" }`. Without the offer the viewer shows just the initial snapshot. Explorer and CLI use the same offer and file exchange as external hosts.

- The viewer atomically writes `part-archive-page.json` via `part-archive-page.tmp`: `{ session, generation, operation: "archive-page", revision, index }`. Match the active session/generation and strictly increasing revision, and accept only integer page numbers 2–100 (page 1 is in the initial snapshot) or `-1` to cancel without waiting for a reply. Start catalog work only on demand. Revalidate the original against the initial snapshot even when serving a cached page.
- Atomically publish `part-archive-page-result.json` via `part-archive-page-result.tmp` (UTF-8 JSON, at most 1 MiB), echoing the five command fields and adding `status: "ok" | "failed" | "cancelled"` and `value`. On success `value` is `{ entries, more }` with 1–500 rows in original catalog order; `more: true` requires exactly 500 rows and means another page exists. For a complete catalog the initial `total` is exact. For a truncated catalog it is a lower bound; the final pageable row may be the end of the verified prefix or current volume. Failure or cancellation uses `value: null`. Never publish a stale result after close, replacement, or cancellation.
- Never exceed 50,000 catalog entries or an 8 MiB ZIP central directory, follow another archive volume, or extract any member to serve a page. Only a complete, unambiguous catalog can authorize extraction. When `archiveEntry: true`, keep its original zero-based ordinal: page `p`, slot `s` is `(p - 1) * 500 + s`. Allow extraction only for explicitly selected, validated members in published pages, never for an unpublished ordinal or a viewer-supplied name or path.
- Stop background work promptly on a newer revision, `-1`, close, or file switch; discard incomplete indexes and release handles before removing the request files. Sorting and search apply to the rows already loaded; the viewer only extends that range on explicit request while sorting or searching.

## Optional keyboard fallback

Normally, FlashPeek takes keyboard focus and handles keys itself. If Windows does not allow the handoff and the host still receives `Esc` or a second `Space` on the same selection while FlashPeek is visible, it can launch `FlashPeek.exe` with `--dismiss-preview=<absolute request path>` (plus `--space` as a second argument for Space, which leaves the preview open while editing). Send this only for the current request whose `ready` marker contains `dismiss-v1`. Do not forward other keys; the user can click FlashPeek to focus it.

On first display, FlashPeek prepares the window while hidden, then raises it and transfers keyboard focus once it is visible. This does not turn on permanent pinning. The `focus-offer` and `focus-ready` files are internal to that handoff; hosts should not create or interpret them.

## Optional text write-back

Set `editable: true` for automatic saving, or `saveMode: "manual"` for saving only after `Ctrl+S` (omit `editable` for manual requests). Send either form only for complete, writable UTF-8 text documents under preview limits, preserving UTF-8 BOM and uniform LF/CRLF line endings, and never for redirected or hard-linked files. When a file is opened read-only because an ancestor directory is a local junction or symbolic link, optionally include `readOnlyReason: "directory-link"` so Preview displays the read-only reason banner.

1. After a short idle delay (autosave) or `Ctrl+S` (manual), Preview atomically writes `save.json` via `save.tmp` containing `{ revision, body }` (LF line endings).
2. The host validates bounds, active authority, and unchanged file identity, then writes the replacement.
3. The host atomically publishes `save-result.json` via `save-result.tmp` with `{ revision, status }` where `status` is `saved`, `conflict`, `limit`, `invalid`, or `error`.

## Optional host actions (navigation, reload, archive entry, per-page PDF text)

- **Neighbor navigation**: Offer `navigable: { previous: boolean, next: boolean }` only for directions the host can handle. The viewer sends `navigate.json` with exactly `{ revision, direction: "previous" | "next" }`, never a path. Resolve the target within the authorized scope. Atomically publish `navigate-result.json` with the same revision, `status: "ok"` and a fresh sibling request UUID in `request`; return `"unavailable"` at a directory boundary, `"invalid"` for malformed fields on a recognized revision, or `"failed"` if staging fails. No failure authorizes a replacement. A dirty or pending save blocks navigation.
- **In-place reload**: Hosts may expose `reloadable: true` and handle `reload.json` (`{ revision }`) by re-reading the same source file from disk. See [live source changes](#live-source-changes) for the exchange and an opt-in change notification.
- **Archive single-entry preview**: For archive overviews with `extractable` entries, the viewer may write `archive-entry.json` (`{ revision, index }`, 0-based) and read the staged bounded copy (up to 32 MiB) without full archive extraction.
- **Per-page PDF text**: When `pdfTextPage: true` is present, `pdf-text.json` accepts `{ revision, page }` (1-based) to extract text for the current page rather than only a document-wide prefix.
- **Additional optional metadata**: `encoding` (detected text encoding), `readOnlyReason` (generalized read-only explanation), `locatable` / `locate` (separate Open and Locate actions), `visualSource` (animated image or SVG source), `noticeDetail` (e.g. missing codec hint), `folderPages` (`{ count, total }` with `folder-page-N.json`), `archiveFormat`, `textPaging` (with `text-chunk.json` → `text-chunk-result.json` for large text Head/Tail/chunk navigation), `videoFrame` (with `video-frame.json` → `video-frame-result.json` for frame stepping and clipboard copy), `font` (when font preview is enabled), `officeImages` / `officeSheets` / `officeSlides`, `archive-entry-result.json.previewRequest` (full preview payload for nested PDF/Office/media), and session `pinned` / `isolated` markers for side-by-side multi-window routing.
- **Optional progressive session parts (v1-compatible)**: Built-in hosts and external hosts that advertise session-part capabilities may deliver a validated first screen upfront and serve subsequent folder pages/stats, native-size PDF thumbnails (preemptible by main page turns), Office slides/sheets/sections, or background-verified cross-volume media playback readiness on demand, tagged with session/generation/revision guards so stale replies are discarded. Hosts that do not advertise these capabilities continue to use standard v1 atomic snapshots without change.

### Selection scope by entry point

- **Explorer** alone can capture a multi-selection in the focused file view (not on the desktop): 2–4,096 distinct local paths in view order. Start at the focused selected item, or the first if none matches. Stage one file at a time; previous/next wraps within that snapshot, never into the containing directory. Failed switches retain the current file. Only `explorerSelection: { position, count }` reaches the viewer: position is 1-based, navigation must advance exactly one step, and reload must preserve position and count.
- **CLI** accepts one local target, not a selection array. Like a single Explorer item, it looks for an eligible neighboring file on demand without wrapping. The bundled directory-neighbor filter currently skips SQLite files; open a database directly to preview it. `--read-only` does not disable reload or paging and must not gain write access after switching or reloading.
- **External hosts** use the public neighbor exchange above, or omit it to offer a single snapshot. The viewer ignores `explorerSelection` outside the Explorer namespace and for nested previews. Do not copy that field or send the selected paths to simulate Explorer authority.

### Live source changes

Use `sourceChanges: true` only with `reloadable: true` on a top-level file snapshot. Both bundled brokers offer this when they have a validated source version, including read-only previews and the currently staged file of an Explorer selection. An external host that opts in monitors its authorized original, not the staged copy. Debounce filesystem events and revalidate the file identity, modification time, and availability against the staged baseline. Don't report the host's own acknowledged saves as external changes; advance the baseline only to the version the host actually wrote. Stage independent media copies, not hard links that could lock or change the original during playback.

1. After an external change, atomically replace `source-change-result.json` (via `source-change-result.tmp`, at most 256 bytes) beside the request with `{ revision, status }`. Use a strictly increasing safe positive integer per request, independent of save and reload revisions. Use `"changed"` when the file can be read, or `"unavailable"` when it is missing or cannot be read. Publish a new `"changed"` revision when it becomes available again. No paths, commands, or document data belong in this message.
2. The viewer automatically requests reload for a clean or read-only preview. If there is a draft, it pauses saving and lets the user retain/copy the draft or explicitly reload. An unavailable source keeps the last preview and offers retry. The viewer never authorizes a save by requesting reload.
3. For `reload.json`, validate that the original is still authorized and stage a fresh sibling UUID with the same display name. Reply atomically in `reload-result.json` with `{ revision, status: "ok", request: "<sibling UUID>" }`, or `{ revision, status: "failed" }` if there is no readable replacement. Keep the old request and staged assets until the viewer acknowledges the successor; a `blocked` or `failed` successor must not retire the old request.

Without `sourceChanges`, legacy hosts still display their staged snapshots and can opt into text conflict recovery using `reloadable`. The viewer does not gain access to the original path in either mode.
