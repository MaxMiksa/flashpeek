# Host protocol v1

Preview is a separate process. The host selects and validates original files and handles requests to open, locate or save them. Preview receives only bounded staging copies; it does not need permission to read or write the host's workspace or to execute files.

## Deliver a preview

Create a random UUID directory under `%APPDATA%\dev.bettercodex.workspace-preview\requests`. Write a UTF-8 JSON file named `request.bcpreview` there. Complete all writes before launching `BetterCodexPreview.exe` in response to the user's gesture, passing the request's absolute path as its only argument. Use this entry point, not its internal runner: it hands keyboard focus to the preview and stops trying if the user switches windows. The same command forwards a second request to a running instance. All request paths and marker files are local.

Common fields: `name` (display name, at most 255 characters), `size` (original byte count), `openable` (show Open rather than Locate), and `zh` (use Simplified Chinese instead of English for labels).

- For text, include `body` (UTF-8 text, at most 160 KiB of source), `ext` (language hint), and `truncated` (whether a prefix was shown). Omit `image`.
- For static images (JPEG up to 32 MiB / 50 MP, PNG, WebP, BMP, first-frame GIF, ICO, TIFF up to 32 MiB / 12 MP), include `image` (a staged basename matching `image-<64 lowercase hex digits>.jpg` or `.png`), `width` and `height` in pixels. Stage the image directly in `requests`, not inside the UUID directory. Reject animated WebP/APNG or oversized files in the host before staging and surface a `limit` or `unsupported` notice.
- If the asset is downscaled, keep `width` and `height` as the original display dimensions and add `imageWidth` and `imageHeight` for the staged pixels. Use the actual staged dimensions for the optional pair. Older viewers ignore the pair and still display the image.
- For a single-page PDF preview (up to 32 MiB / 50 MP DIPs), render page 1 to a bounded static image, include `image`, `width`, `height`, `imageWidth`, `imageHeight`, and add positive integer `pageCount`.
- For a video poster, stage only a static JPEG or PNG and add `poster: true`. The shipped helper accepts bounded, seekable local MP4/H.264 input. It does not play media, pass a URL to the decoder, or pass the original video or its path to the viewer. An older viewer displays the poster as an ordinary image.
- For a local file that cannot be rendered (unsupported type, over current limits, or decode/load failure), omit both `body` and `image` and include `notice: { kind, code? }`, where `kind` is `"unsupported"`, `"limit"`, or `"failed"`, and optional `code` refines the localized message (for example `"too-large"`, `"too-many-pixels"`, `"invalid-text"`, `"invalid-image"`, `"media-failed"`, `"timeout"`, or `"cloud-only"`). Preview renders a compact status card with the file name, size, localized explanation, and Open/Locate action, and writes `presented` and `ready` normally. Hosts should not fall back to third-party preview apps.

Do not put original file paths or executable commands in the request. Reusing a staged basename for identical bytes enables decoding cache hits; do not reuse a basename for different bytes. Both Better-Codex and the bundled Windows host should use content-keyed basenames within their own staging directories.

Markdown uses the same text request. An `ext` of `md` or `markdown`, or a matching filename suffix, enables formatted preview. Inline HTML is shown as text and embedded images show alt text without loading. Only HTTP(S) links can open, in the browser and only when clicked; relative paths and document anchors are not followed.

### Optional parallel media preparation

For the complete package that ships `PreviewRequestHost.exe`, a host can start the viewer while decoding a large image or video poster. In the UUID directory, create an empty `preparing` marker, then a zero-byte `request.bcpreview`, and launch normally. Keep the window hidden until the complete request is available. Once the asset is staged and the selection has been reauthorized, write the final JSON to `request.tmp` and atomically replace `request.bcpreview` in the same directory. If preparation fails while the request is still current, publish a final `notice` (`kind: "failed"` or `"limit"`) payload via the same atomic replace so the viewer immediately displays the failure card instead of waiting out the timer. On cancellation (superseded by a newer request or focus loss), write a `cancelled` marker beside `request.bcpreview` before cleaning up so the waiting viewer exits immediately instead of polling for up to 3.3 seconds. With older or incomplete packages, always stage the complete request before launching.

## Handle replies

Preview creates marker files beside the request:

- `ready`: the preview accepted and rendered the request (including status notices). This marker is empty in older builds; `dismiss-v1` advertises the optional keyboard fallback below.
- `presented`: the window has been shown for this request. This is an internal activation marker; hosts should clean it up but still use `ready` to determine whether rendering succeeded.
- `failed`: the viewer rejected a malformed request or could not load the staged image. Do not hand the file off to another preview app; surface a failure notice or record the failure reason cleanly.
- `open`: the user clicked Open or Locate. Reauthorize the original host selection before acting; this marker grants no authority by itself.
- `closed`: the request was dismissed, replaced, or skipped in favor of a newer request.
- `recycle`: the runner is exiting to release decoded images. The marker may contain the exiting runner's decimal PID (written atomically via `recycle.tmp`). The host must wait for that runner process to exit (with a bounded timeout) before resending the same pending request, rather than relying on a fixed sleep alone. It was not shown.
- `blocked`: the runner declined this replacement while the visible editor has unsaved changes. Do not revoke the visible request; keep draft protection clear so the user can retry once changes are saved or discarded.

Host-written control marker:

- `cancelled`: written by the host when an in-flight `preparing` request is superseded or abandoned, telling the viewer to stop waiting immediately.

The host owns cleanup. Keep the staged image available while it is being displayed (resizing can trigger another decode); remove completed requests and no-longer-used image files on close or replacement, and prune abandoned copies on later use. The viewer accepts no original-path payload and needs no inbound network listener.

The bundled Windows shortcut listener uses an isolated `requests/windows` directory for both its request folders and content-keyed image assets so that host cleanup does not touch its files. It uses the same save modes, status notices, and cache reuse rules as Better-Codex and handles write-back to the selected file; its Open/Locate reply only selects the original in Explorer. External hosts should keep using the `requests` layout above.

## Optional keyboard fallback

Windows can leave keyboard focus in the host even when the preview window is visible. If the host still receives Esc or a second Space on the same file selection, it can launch `BetterCodexPreview.exe` with `--dismiss-preview=<absolute request path>`. Add `--space` as a second argument for Space, which leaves the preview open while editing. Send this only for the current request whose `ready` marker contains exactly `dismiss-v1`. The running viewer dismisses only that request and applies its usual save and discard checks. No global keyboard shortcut is needed.

## Optional text write-back

Set `editable: true` for automatic saving, or `saveMode: "manual"` for saving only after Ctrl+S. **Omit `editable` for manual requests** so old viewers do not autosave them. Send either form only for a complete, writable text document the host can safely save. The built-in Windows listener and Better-Codex limit editing to supported UTF-8 documents under the preview limits, preserve a UTF-8 BOM and uniform LF/CRLF line endings, and do not allow editing redirected or hard-linked files. Requests with neither field stay read-only; older viewers ignore `saveMode` and show manual requests as read-only.

1. After a short idle delay for autosave, or upon Ctrl+S for manual saving, Preview writes `save.tmp` in the request directory and renames it to `save.json`. The UTF-8 JSON holds only `revision` (an increasing positive integer) and `body` (the complete text, with LF line endings). Preview waits for the reply before sending the next revision.
2. The host consumes `save.json`, validates its bounds and current request authority, checks that the selected original has not changed, and replaces it. There is no destination path in the save request.
3. The host publishes `save-result.json` via a rename from `save-result.tmp`. Its fields are `revision` and `status`: `saved`, `conflict` (the original or authorization changed), `limit` (unsupported content or too large), `invalid` (config syntax check failed; keep the draft), or `error`. Keep only the latest reply, and remove save payloads, replies and temporary files with the request.

For the bundled Windows listener, Preview checks structured configuration syntax before publishing a save payload. Better-Codex checks it in the host before replacing the file. Both use the same parser versions and keep invalid changes in the editor. The Windows listener still validates payload bounds and original file identity independently of the viewer.
