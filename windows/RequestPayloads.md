# Preview request extensions

External hosts can use the same read-only payloads as the bundled Explorer and CLI hosts. Start `Preview.exe` with the absolute path of `request.previewreq` in a UUID directory under `%APPDATA%\dev.preview.windows\requests`. Stage the files before publishing the UTF-8 request, and keep the request and assets alive until the viewer writes `closed`, `open`, or `failed`. The host handles `open` against its own authorized selection; the viewer never receives the original path. The bundled hosts additionally use their reserved `requests/windows` and `requests/cli` namespaces.

### Optional warm standby (viewer integration)

The launcher passes `PREVIEW_WARM_STANDBY_MS` to the runner: default 2500, clamped to 0–5000, with 0 for independent windows. A viewer adopting this contract needs to allowlist the variable in its process capabilities. Legacy viewers may ignore it and exit immediately.

- On accepted close, hide immediately, cancel old request work and release the content/player. Then publish the normal terminal marker (`closed`, `open` or `locate`). This is the broker's permission to release leases and files; it must not wait for the renderer to quit.
- Only the primary runner, now hidden and idle, may atomically publish the regular file `requests/warm-<pid>` containing its decimal PID. Arm a one-shot quit timer for the configured interval. For 0, skip the marker and quit immediately; do not use standby for recycle or an unsaved-close veto.
- On a `secondInstance` with a valid request path, cancel standby and remove the marker before asynchronous payload reads. Continue with ordinary request validation; if the new request fails and the runner is still idle, quit. Check the close generation around asynchronous cleanup so an old close cannot re-arm or quit a newly active runner. On timeout remove the marker and quit. The launcher verifies the window's executable, PID and marker freshness; otherwise it uses normal single-instance startup. Never use the marker to extend the timeout or hold request assets.

When the bundled broker advertises a direction in `navigable`, it means the command is available, not that the broker has already found a neighbor. It enumerates on demand and may reply `unavailable` at either boundary.

**Explorer multi-selection (bundled Windows broker only).** The broker snapshots the focused Explorer view's selected paths in view order, starts at the focused selected file (or the first selected row if focus is outside the selection), and rechecks the snapshot before publishing. The request includes only `explorerSelection: { position, count }` (one-based position, up to 4,096 items), never the list of source paths. The existing `navigate.json` command stages only the requested neighbor and wraps at the ends; reload keeps the same position. The viewer keeps the current file until the candidate is accepted and vetoes the switch if any draft or save is pending. Single selections, the desktop, CLI and external hosts keep the existing behavior.

In addition to `name`, `size`, `zh`, and `openable`, send exactly one content form. These forms are never editable.

## Graphviz source

For top-level `.dot` and `.gv` filenames (case insensitive), send standard text fields `{ body, ext, encoding, truncated }`. The filename identifies Graphviz; do not send a format tag. `ext` is lowercase without the dot, `size` is the original byte length, and `body` is inert decoded source (not SVG). Omit `editable`, `saveMode` and `textPaging`. Do not run a process or resolve anything referenced by the source.

Read at most 64 KiB from the original and keep the decoded source at most 64 KiB when encoded as UTF-8. Accept strict UTF-8 (with or without BOM), UTF-16 with a BOM or a consistent ASCII/NUL byte lane, and BOM-marked UTF-32. Do not include the BOM in `body` or split a character at the boundary. Set `truncated: true` if either byte limit clips the source; show that body as a read-only excerpt and do not parse it. Invalid UTF or binary input uses the existing `invalid-text` notice. External hosts use the same read-only payload as Explorer and CLI.

## Folder and archive overview

Use `overview: { kind, files, folders, total, bytes, packedBytes, compression, truncated, timedOut, listLimited, skipped, entries }`. Sizes are nonnegative safe integer bytes; counts are nonnegative integers and `total = files + folders`.

- For `kind: "folder"`, totals cover the scanned subtree and `entries` lists up to 500 sorted top-level items. `packedBytes` is zero and `compression` is null. Stop at 5,000 visited items or the scan deadline, mark partial totals with `truncated`, and set `timedOut` if the deadline was reached. Do not descend through links, junctions, or offline placeholders. With `openable: true`, clicking Open folder asks the host to open the folder in Explorer.
- For `kind: "zip"`, read the central directory only. `entries` contains the first 500 records; `listLimited` says there are more. `compression` is `1 - packedBytes / bytes`, or null for an empty archive. Do not open entry streams or extract files. For damaged or over-budget catalogs, publish a notice with `invalid-zip` or `zip-limit` instead.
- For `kind: "rar"`, read only RAR4/RAR5 block headers. The same size, packed-size and encryption fields apply as for ZIP. Set `truncated: true` and `compression: null` when the totals are partial (for example, a split volume).
- For `kind: "7z"`, list entries without extracting. Per-entry packed sizes and flags are not exposed by the Windows listing: send `packed: 0`, `encrypted: false`, `packedBytes: 0`, and `compression: null`. For RAR or 7z catalog failures, use `archive-encrypted`, `invalid-archive`, `archive-unavailable`, `archive-limit`, or `timeout` as appropriate.
- A row is `{ name, directory, encrypted, size, packed, modified }`. `name` is inert display text (up to 256 UTF‑16 code units), not a destination or a URL. Folder rows use the basename and Unix milliseconds for `modified`; archive rows use the entry path and can set `modified` to zero.

## Office documents

For a `.docx`, `.xlsx`, or `.pptx` filename, send `{ body, bodyFormat: "office-markdown", truncated }`. Keep the UTF-8 Markdown within 160 KiB and omit `editable` and `saveMode` entirely. The viewer treats images, HTML and links as inert. Escape extracted text before adding Markdown structure and never load external relationships or execute formulas, macros, or embedded content.

Word uses headings, paragraphs, lists, and tables. Excel uses named worksheet sections with used row and column bounds, up to 120 rows × 64 columns per sheet (cached values only), and PowerPoint uses numbered slide sections in presentation order. Mark excerpts and clipped content with `truncated: true`. Send a normal `notice` with `office-legacy`, `office-protected`, `invalid-office`, `office-limit`, or `timeout` when a preview is unavailable; the existing Open/Show file action still applies.

- `officeImages: [{ asset, width, height, imageWidth, imageHeight }]` lists up to 16 validated Word rasters. Only a matching Markdown `../<asset>` reference to a listed `image-<64 lowercase hex digits>.(jpg|png)` in the namespace root is eligible for rendering. Never follow other image URLs.
- `officeSheets: [{ name, columns: [{ index, label, widthChars }], cells: [{ row, column, type, align, header, bold }] }]` contains optional, bounded style hints. Coordinates are one-based; `type` is `text | number | date | boolean | error`, and `align` is `left | center | right`. Absent cells have no hint; render the Markdown as before.
- `officeSlides: [{ index, title, snippet }]` is a bounded one-based presentation outline. Treat both strings as plain text.

## PDF paging

Send the first `image` and its display and staged dimensions as for a still image. To enable paging, add `pageCount` and `page` (positive, 1-based; start with `page: 1`). Without `page`, the viewer keeps the legacy still preview.

1. After readiness, the viewer atomically renames `pdf-page.tmp` to `pdf-page.json`, carrying `{ revision, page }`. There is at most one outstanding command. Revisions are increasing positive safe integers scoped to the request directory.
2. Consume the command only for the active request. Validate its revision, page range, and the original file's unchanged identity. Stage the new content-keyed `image-<64 lowercase hex digits>.png` or `.jpg` alongside the first image, in the request namespace, not the UUID directory.
3. Atomically rename or replace `pdf-page-result.tmp` as `pdf-page-result.json`. Return `{ revision, status: "ok", page, pageCount, image, width, height, imageWidth, imageHeight }` as one snapshot; on failure return only `{ revision, status: "invalid" | "failed" }`. Keep the current and previous images live until the viewer can adopt the new snapshot. Remove command, result, and temporary files when cleaning up.

## Local playback

Use `media: { kind: "audio" | "video", asset, durationMs, width, height }`. Stage exactly `size` bytes in the UUID directory with an allowlisted basename `media.<ext>`: `mp3`, `wav`, `m4a`, `flac`, `ogg`, `aac`, `wma`, `mp4`, `m4v`, `mov`, `webm`, or `mkv`, matching the media kind. Use a bounded regular file (16 bytes to 128 MiB), never a link, playlist, remote reference, or path to the original. Probe the native duration and dimensions, reject external track references, and keep the staged bytes immutable throughout playback. `durationMs` is positive and at most seven days; dimensions are both zero for audio, otherwise at most 2,048 per side and 3 million pixels. Do not pass additional source URLs or commands.

Playback starts paused. The viewer handles native playback, seeking, volume, mute, and engine teardown; there is no playback process or control channel for the host to keep alive. If probing or playback fails, use a bounded `poster: true` image or a `media-failed` notice, rather than launching an external player.

## Additional Windows broker operations

Commands share the PDF revision and atomic publication rules. Use a single outstanding command per operation and read only the matching revision.

- **Text:** `textPaging: { totalBytes, chunkStart, chunkEnd, hasPrevious, hasNext, mode }` is present for texts over 160 KiB. Offsets are zero-based byte positions and `chunkEnd` is exclusive. Send `text-chunk.json { revision, action, offset? }`; `head` restores the default head, `tail` reads the end, and `next`/`prev` page from the current end/start. An explicit offset replaces that starting boundary for `next`/`prev`, rounded forward to a character boundary. `text-chunk-result.json` returns `{ revision, status: "ok", body, encoding, textPaging }`, or a non-success status (`end`, `changed`, `invalid`, `invalid-text`, `timeout`). Reopen a changed log rather than combining different versions.
- **Video:** With `videoFrame: true`, send `video-frame.json { revision, positionMs, copyToClipboard? }`, with integer milliseconds. On success, `video-frame-result.json` includes the echoed `positionMs`, `frameTime100ns`, optional `nextPositionMs`, raster dimensions, and a session-relative `video-frame-<32 lowercase hex digits>.jpg` asset. A copy request adds `clipboardStatus: "ok" | "busy" | "failed"`; copying is never implicit.
- **Archive:** The existing selected entry response may also contain `previewRequest`, a sibling UUID with a complete standard `request.previewreq`. Prefer that nested request for PDF, Office, and local playback; the parent keeps it alive until another entry succeeds or the archive closes. Mark the nested request `ready` in order to use its content operations. It is read-only and can never open the underlying extracted file.
- **RAW and fonts:** RAW returns a normal raster or `raw-preview-unavailable` with `noticeDetail`. Fonts return a normal raster with `font: { name, family, weight, style, hasCjk }` when enabled, or an unsupported `font-preview-disabled` notice by default. `hasCjk: false` indicates the Chinese specimen is not rendered in the selected font.
- **Window routing:** `--new-window` requests an independent runner. A presented viewer may atomically publish `pinned` containing its runner's decimal PID and remove it on unpin. `isolated` is launcher-owned and records which runner serves its UUID. Neither marker authorizes any access to the original path.

**Opening a child window (optional).** A source-owning broker may offer
`childWindow: "folder" | "markdown"`. On an explicit click the viewer sends
`child-open.json` with `{revision,index,name}` (zero-based catalog index, not
the sorted display position) or `{revision,href}`. The host publishes
`child-open-result.json` with the same revision and `status: "opened" | "failed"`.
This mailbox is not navigation: neither success nor failure supersedes the parent.
The Windows broker checks a folder row against the live directory identity and
its prefix/index, or a Markdown destination against the verified source and its
containing directory tree. It neither follows redirects nor opens targets through
the shell. Web links and same-document anchors do not enter this mailbox.
Archive entries retain their existing inline protocol.
