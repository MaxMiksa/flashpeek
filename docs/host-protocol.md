# Host protocol v1

Preview is a separate process. The host selects and validates original files and handles requests to open or locate them. Preview receives only bounded staging copies; it does not need permission to read the host's workspace or to execute files.

## Deliver a preview

Create a random UUID directory under `%APPDATA%\dev.bettercodex.workspace-preview\requests`. Write a UTF-8 JSON file named `request.bcpreview` there. Complete all writes before launching `BetterCodexPreview.exe`, passing the request's absolute path as its only argument. The same command forwards a second request to a running instance. All request paths and marker files are local.

Common fields: `name` (display name, at most 255 characters), `size` (original byte count), `openable` (show Open rather than Locate), and `zh` (use Simplified Chinese instead of English for labels).

- For text, include `body` (UTF-8 text, at most 160 KiB of source), `ext` (language hint), and `truncated` (whether a prefix was shown). Omit `image`.
- For a static JPEG/PNG, include `image` (a staged basename matching `image-<64 lowercase hex digits>.jpg` or `.png`), `width` and `height` in pixels. Stage the image directly in `requests`, not inside the UUID directory. Reject animated or oversized files in the host before staging; Better-Codex uses 12 MiB and 12 megapixels as limits.

Do not put original file paths or executable commands in the request. Reusing a staged basename for identical bytes enables decoding cache hits; do not reuse a basename for different bytes.

Markdown uses the same text request. An `ext` of `md` or `markdown`, or a matching filename suffix, enables formatted preview. Inline HTML is shown as text and embedded images show alt text without loading. Only HTTP(S) links can open, in the browser and only when clicked; relative paths and document anchors are not followed.

## Handle replies

Preview creates empty marker files beside the request:

- `ready`: the preview accepted and rendered the request.
- `failed`: it rejected the request or could not load the image. The host may fall back to another viewer on failure or timeout.
- `open`: the user clicked Open or Locate. Reauthorize the original host selection before acting; this marker grants no authority by itself.
- `closed`: the request was dismissed or replaced.
- `recycle`: the runner is exiting to release decoded images. Resend the same pending request once the old runner has had time to exit. It was not shown.

The host owns cleanup. Keep the staged image available while it is being displayed (resizing can trigger another decode); remove completed requests and no-longer-used image files on close or replacement, and prune abandoned copies on later use. The viewer accepts no original-path payload and needs no inbound network listener.
