# Host protocol v1

Use this interface to show a **read-only snapshot** without giving FlashPeek the original path. The host authorizes the selection, prepares the content, handles Open and Locate, and cleans up staged files. FlashPeek runs as a separate process.

For editing, local change detection, native PDF paging, or folder navigation, pass an authorized local path to the [CLI](cli.md) instead. Use `--read-only` to disable edits and add `--wait` for HTML source rather than browser dispatch. Do not pass a workspace path if the viewer must not access it.

The [v1 parser](../native/core/HostProtocolV1.cpp) accepts some legacy metadata that the [native viewer](../native/ui/Phase3Views.cpp) does not act on. See [compatibility limits](#compatibility-limits) before porting a host.

## Run the example / 运行示例

From the repository root, point the [sample host](../examples/preview-snapshot.ps1) at the extracted native viewer. It stages only “Hello”, opens an independent read-only window, waits for a terminal marker, then removes its own files. Close it within five minutes. If the wait times out, the sample keeps the session for inspection instead of deleting active content.

```powershell
.\examples\preview-snapshot.ps1 -ExePath .\dist\native\FlashPeek.exe
```

在仓库根目录运行，按实际解压路径调整参数。示例只暂存 “Hello”，不传原文件；关闭独立预览后清理本次请求。五分钟后若仍未关闭，会保留会话并提示路径。真实宿主应使用新的 UUID，等到终止回执再清理，不能把启动进程返回当作预览完成。

## Deliver a preview

1. Create a fresh lowercase UUID directory under `%APPDATA%\dev.flashpeek.windows\requests`. Use local files, not links or cloud placeholders.
2. Stage all assets, then write `request.previewreq` in that directory as UTF-8 JSON (at most 1 MiB, including JSON escaping). Do not include original paths, executable commands, or derived UI models.
3. In response to the user's gesture, run `FlashPeek.exe "<absolute path to request.previewreq>"`. Use `--new-window` for an independent preview; otherwise a running tray instance may reuse its window. Watch the [reply markers](#handle-replies), not just the launcher's exit code.

Minimal example (a 5-byte text file):

```json
{"name":"hello.txt","size":5,"body":"Hello","truncated":false}
```

Required fields: `name` (nonempty display name, up to 255 UTF-16 code units) and `size` (original byte count). Optional booleans: `openable`, `locatable`, and `zh` (Simplified Chinese labels). Send exactly one of the following content forms:

- **Text & Markdown**: Include `body` (UTF-8 text, at most 160 KiB of source), `ext` (language hint), and `truncated` (whether a prefix was shown). Omit `image`. An `ext` of `md` or `markdown`, or a matching filename suffix, enables formatted preview. HTML stays in source view. Do not rely on interactive links or external image loading.
- **Graphviz (read-only)**: For a `.dot` or `.gv` filename, send plain `body`, original byte `size`, and `truncated`. Limit both input and staged UTF-8 text to 64 KiB; set `truncated: true` for a prefix. Omit edit/save fields, images, layout data and commands. The viewer computes the summary locally, even if a different language hint was supplied. Flat graphs support up to 1,500 lines, 256 nodes and 512 edge occurrences. Attributes are inert. Unsupported syntax (including subgraphs and HTML labels) falls back to read-only source; exceeding a limit shows only a source excerpt.
- **Office documents (read-only)**: For `.docx`, `.xlsx`, or `.pptx`, send `{ body, bodyFormat: "office-markdown", truncated }` within 160 KiB and omit `editable` and `saveMode`. Escape extracted text before adding Markdown structure; do not embed images, HTML, or links. Use a `notice` with `office-legacy`, `office-protected`, `invalid-office`, `office-limit`, or `timeout` when unavailable.
- **SQLite databases (read-only)**: For `.sqlite`, `.sqlite3`, and `.db`, stage the [table directory and first table](#sqlite-tables), not the database itself.
- **Jupyter Notebooks (read-only)**: For `.ipynb`, send `notebook: true` and stage the complete, unchanged UTF-8 v4 JSON as `notebook.json` in the UUID directory. Its byte length must match `size`. Above 4 MiB send `notice: { kind: "limit", code: "notebook-limit" }` instead. Do not supply paths, edit/save capabilities, or pre-rendered HTML. A complete small Notebook in the ordinary read-only `body` form uses the same parser.
- **Static images and PDF stills**: Stage a JPEG or PNG (up to 32 MiB) directly in `requests`, **one level above** the UUID directory. Set `image` to `image-<64 lowercase hex digits>.jpg` or `.png`, and `width` / `height` to original dimensions (up to 12,000 per side and 50 MP). The staged bitmap must fit within 2,048 per side and 3 MP. If downscaled, supply its actual `imageWidth` / `imageHeight`, neither larger than the original. For a PDF, render the chosen page yourself; the image is a still, not an interactive PDF.
- **Local audio & video playback**: Include `media: { kind: "audio" | "video", asset, durationMs, width, height }`, staging exactly `size` bytes (16 bytes to 128 MiB) inside the UUID directory under allowlisted basename `media.<ext>` (`mp3`, `wav`, `m4a`, `flac`, `ogg`, `aac`, `wma`, `mp4`, `m4v`, `mov`, `webm`, `mkv`). Dimensions are zero for audio and at most 2,048 per side / 3 MP for video. Playback starts paused and is fully managed by the viewer. If playback is unavailable, fall back to a `poster: true` image or a `media-failed` notice.
- **Folder & archive overview (read-only)**: Include `overview: { kind, files, folders, total, bytes, packedBytes, compression, truncated, timedOut, listLimited, skipped, entries }` where `kind` is `"folder"`, `"zip"`, `"rar"`, or `"7z"`. Supply at most 500 entries, each `{ name, directory, encrypted, size, packed, modified }`. Set `total = files + folders` (at most 5,000 for folders, 50,000 for archives). Use `packedBytes: 0` and `packed: 0` for folders and 7z. Set `compression` to `1 - packedBytes / bytes` for nonempty ZIPs and non-truncated RARs with nonzero `bytes`, otherwise `null`. Set `truncated` if `timedOut` is true.
- **Status notice**: For an unsupported, oversized, or unreadable item, omit content payloads and include `notice: { kind, code? }`, where `kind` is `"unsupported"`, `"limit"`, or `"failed"`, and optional `code` refines the localized message (for example `"too-large"`, `"too-many-pixels"`, `"invalid-text"`, `"invalid-image"`, `"media-failed"`, `"invalid-zip"`, `"zip-limit"`, `"archive-encrypted"`, `"invalid-archive"`, `"archive-unavailable"`, `"archive-limit"`, `"office-legacy"`, `"office-protected"`, `"invalid-office"`, `"office-limit"`, `"timeout"`, or `"cloud-only"`).

Notebook limits: first 200 cells, up to 16 outputs per cell and 192 per file, 8,192 UTF-16 units / 128 lines per text field and 128 Ki units overall. Supported outputs are streams, saved plain text, and error names/messages. Images, widgets, HTML, JavaScript, and tracebacks are skipped. No kernel runs.

### SQLite tables

Check the 16-byte `SQLite format 3\0` signature before extracting data. An unrelated `.db` uses the normal unsupported-file notice. For a damaged or locked SQLite source, use `notice: { kind: "failed", code: "sqlite-unavailable" }`. Open the database read-only; never load extensions, recover or modify the source, or accept SQL from the viewer. List ordinary tables by name, excluding internal, virtual, and shadow tables and views.

- Send `sqlite: { tables, tablesLimited, first }`, with up to 128 plain-text table names (120 UTF-16 code units each) and a Boolean `tablesLimited`. Set `first` to the table for index 0, or `null` only if the list is empty. Omit edit and save capabilities.
- A table is `{ columns, rows, rowsLimited, columnsLimited }`. Include 1–16 columns with `{ name, type }` (plain text, at most 120 UTF-16 code units each; `type` can be empty), and up to 200 rows with one cell per column. Use strings (up to 96 UTF-16 code units) for text and numbers, `null` for SQL NULL, and a nonnegative safe integer for BLOB **byte count** only. Clip long text with an ellipsis and set the corresponding limit flag when omitting rows or columns.
- For native clients, send just the first table and set `tablesLimited: true` if others were omitted. The parser requires matching `sessionParts` for multiple names, but the viewer does not request more tables.

### Optional parallel media preparation

To stage an asset while launching, create an empty `preparing` marker and a zero-byte `request.previewreq` beside it. Launch as above. The CLI waits up to 10 seconds **before dispatch**, without opening a preview window. Reauthorize the selection and atomically replace the empty file with complete JSON or a notice. To abandon preparation, create `cancelled` before cleanup. Cancellation during this wait does not require a `closed` reply.

## Handle replies

Watch the UUID directory for these files:

| Marker | Meaning |
| --- | --- |
| `presented` | The viewer has shown the window. This does not prove that decoding has finished or that it owns keyboard focus. |
| `ready` | The preview is ready, possibly showing a notice. The contents `dismiss-v1` indicate [keyboard fallback](#optional-keyboard-fallback). |
| `blocked` | A replacement was refused, for example because the current preview has a draft. Keep the previous session alive. |
| `failed` | The request or asset could not be loaded. Invalid request paths may fail without a marker. |
| `closed` | The user dismissed the preview or another preview replaced it. |
| `open` / `locate` | The preview was dismissed for an action. Reauthorize the original before opening it or revealing it in Explorer. If `locatable` is omitted, Locate also uses `open`. |

`open` and `locate` are terminal markers, not followed by a separate `closed`. Keep files available until the session ends. Never reuse a basename for different image bytes, or remove an image while another session uses it. Clean up only requests your host owns; handle abandoned launches and failed writes with a timeout.

## Optional keyboard fallback

Normally, FlashPeek takes keyboard focus and handles keys itself. If Windows does not allow the handoff and the host still receives `Esc` or a second `Space` on the same selection while FlashPeek is visible, it can launch `FlashPeek.exe` with `--dismiss-preview=<absolute request path>` (plus `--space` as a second argument for Space). Send this only for the current request whose `ready` marker contains `dismiss-v1`. Do not forward other keys; the user can click FlashPeek to focus it.

## Compatibility limits

This document describes the native ZIP, not legacy protocol extensions. The native viewer does not emit `save.json`, `navigate.json`, `child-open.json`, `reload.json`, PDF commands, archive-entry commands, or progressive part requests. It does not emit `recycle`. Omit the corresponding capability flags: a successfully parsed manifest is not feature negotiation.

### Live source changes

The native viewer does not monitor a hosted original or consume `source-change-result.json`. To refresh a snapshot, revalidate the source and publish a new UUID request. Never mutate an active snapshot in place. If replacement is blocked, retain the existing session.
