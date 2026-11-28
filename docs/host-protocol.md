# Host protocol v1

Preview is a separate process. The host selects and validates original files and handles requests to open, locate or save them. Preview receives only bounded staging copies; it does not need permission to read or write the host's workspace or to execute files.

## Deliver a preview

Create a random UUID directory under `%APPDATA%\dev.bettercodex.workspace-preview\requests`. Write a UTF-8 JSON file named `request.bcpreview` there. Complete all writes before launching `BetterCodexPreview.exe` in response to the user's gesture, passing the request's absolute path as its only argument. Use this entry point, not its internal runner: it hands keyboard focus to the preview and stops trying if the user switches windows. The same command forwards a second request to a running instance. All request paths and marker files are local.

Common fields: `name` (display name, at most 255 characters), `size` (original byte count), `openable` (show Open rather than Locate), and `zh` (use Simplified Chinese instead of English for labels).

- For text, include `body` (UTF-8 text, at most 160 KiB of source), `ext` (language hint), and `truncated` (whether a prefix was shown). Omit `image`.
- For a static JPEG/PNG, include `image` (a staged basename matching `image-<64 lowercase hex digits>.jpg` or `.png`), `width` and `height` in pixels. Stage the image directly in `requests`, not inside the UUID directory. Reject animated or oversized files in the host before staging; Better-Codex uses 12 MiB and 12 megapixels as limits.
- If the asset is downscaled, keep `width` and `height` as the original display dimensions and add `imageWidth` and `imageHeight` for the staged pixels. Use the actual staged dimensions for the optional pair. Older viewers ignore the pair and still display the image.
- For a video poster, stage only a static PNG and add `poster: true`. The shipped helper accepts bounded, seekable local MP4/H.264 input. It does not play media, pass a URL to the decoder, or pass the original video or its path to the viewer. An older viewer displays the poster as an ordinary image.

Do not put original file paths or executable commands in the request. Reusing a staged basename for identical bytes enables decoding cache hits; do not reuse a basename for different bytes.

Markdown uses the same text request. An `ext` of `md` or `markdown`, or a matching filename suffix, enables formatted preview. Inline HTML is shown as text and embedded images show alt text without loading. Only HTTP(S) links can open, in the browser and only when clicked; relative paths and document anchors are not followed.

### Optional parallel media preparation

For the complete package that ships `PreviewRequestHost.exe`, a host can start the viewer while decoding a large image or video poster. In the UUID directory, create an empty `preparing` marker, then a zero-byte `request.bcpreview`, and launch normally. Keep the window hidden until the complete request is available. Once the asset is staged and the selection has been reauthorized, write the final JSON to `request.tmp` and atomically replace `request.bcpreview` in the same directory. On cancellation, remove the draft and staged assets. Preview waits for at most 3.3 seconds after it sees the preparation marker. With older or incomplete packages, always stage the complete request before launching.

## Handle replies

Preview creates marker files beside the request:

- `ready`: the preview accepted and rendered the request. This marker is empty in older builds; `dismiss-v1` advertises the optional keyboard fallback below.
- `presented`: the window has been shown for this request. This is an internal activation marker; hosts should clean it up but still use `ready` to determine whether rendering succeeded.
- `failed`: it rejected the request or could not load the image. The host may fall back to another viewer on failure or timeout.
- `open`: the user clicked Open or Locate. Reauthorize the original host selection before acting; this marker grants no authority by itself.
- `closed`: the request was dismissed, replaced, or skipped in favor of a newer request. Do not start another preview provider for it.
- `recycle`: the runner is exiting to release decoded images. Resend the same pending request once the old runner has had time to exit. It was not shown.
- `blocked`: the runner declined this replacement while the visible editor has unsaved changes. Do not fall back or revoke the visible request; the user can retry once its changes are saved or discarded.

The host owns cleanup. Keep the staged image available while it is being displayed (resizing can trigger another decode); remove completed requests and no-longer-used image files on close or replacement, and prune abandoned copies on later use. The viewer accepts no original-path payload and needs no inbound network listener.

The bundled Windows shortcut listener uses an isolated `requests/windows` directory for both its request folders and image assets so that host cleanup does not touch its files. It uses the same save modes as Better-Codex and handles write-back to the selected file; its Open/Locate reply only selects the original in Explorer. External hosts should keep using the `requests` layout above.

## Optional keyboard fallback

Windows can leave keyboard focus in the host even when the preview window is visible. If the host still receives Esc or a second Space on the same file selection, it can launch `BetterCodexPreview.exe` with `--dismiss-preview=<absolute request path>`. Add `--space` as a second argument for Space, which leaves the preview open while editing. Send this only for the current request whose `ready` marker contains exactly `dismiss-v1`. The running viewer dismisses only that request and applies its usual save and discard checks. No global keyboard shortcut is needed.

## Optional text write-back

Set `editable: true` for automatic saving, or `saveMode: "manual"` for saving only after Ctrl+S. **Omit `editable` for manual requests** so old viewers do not autosave them. Send either form only for a complete, writable text document the host can safely save. The built-in Windows listener and Better-Codex limit editing to supported UTF-8 documents under the preview limits, preserve a UTF-8 BOM and uniform LF/CRLF line endings, and do not allow editing redirected or hard-linked files. Requests with neither field stay read-only; older viewers ignore `saveMode` and show manual requests as read-only.

1. After a short idle delay for autosave, or upon Ctrl+S for manual saving, Preview writes `save.tmp` in the request directory and renames it to `save.json`. The UTF-8 JSON holds only `revision` (an increasing positive integer) and `body` (the complete text, with LF line endings). Preview waits for the reply before sending the next revision.
2. The host consumes `save.json`, validates its bounds and current request authority, checks that the selected original has not changed, and replaces it. There is no destination path in the save request.
3. The host publishes `save-result.json` via a rename from `save-result.tmp`. Its fields are `revision` and `status`: `saved`, `conflict` (the original or authorization changed), `limit` (unsupported content or too large), `invalid` (config syntax check failed; keep the draft), or `error`. Keep only the latest reply, and remove save payloads, replies and temporary files with the request.

For the bundled Windows listener, Preview checks structured configuration syntax before publishing a save payload. Better-Codex checks it in the host before replacing the file. Both use the same parser versions and keep invalid changes in the editor. The Windows listener still validates payload bounds and original file identity independently of the viewer.
