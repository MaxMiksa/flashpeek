## What changed

<!-- Describe the user-visible change and how to verify it. Attach before/after screenshots for visual changes. -->

## Cross-entry consistency (required for behavior changes)

- [ ] Explorer/Desktop Space, CLI, and the [generic host protocol](https://github.com/MaxMiksa/flashpeek/blob/main/docs/host-protocol.md) share the same core FlashPeek behavior (format support, editability, save mode, unsaved changes, save failures, and external edits).
- [ ] Any unavoidable platform, permission, or safety difference is documented with its reason and fallback; protections are never relaxed to force parity.

## Real Windows desktop checklist (conditional — check only areas touched by this PR)

Run the packaged build in an interactive Windows session when this PR touches the corresponding area. Unrelated items do not need N/A boilerplate.

- [ ] **Window / Hotkey / Explorer selection:** Open real files in Explorer and on the desktop with Space, dismiss with Space/Esc, and switch files; confirm Space is not intercepted in rename fields, search boxes, or file dialogs, and verify OS keyboard focus when window presentation changes.
- [ ] **Theme / Top bar / Tray icon:** Switch Windows app appearance light → dark → light with a preview open; confirm the preview follows app appearance while the tray icon/menu follow Windows system appearance.
- [ ] **Editor / Save / Conflict handling:** Make at least two successive edits in one preview (autosave and Ctrl+S) and verify each reaches disk; confirm unsaved drafts, save failures, and external edits are never silently lost or overwritten.
- [ ] **Smart residency / Prewarm:** Foreground Explorer to verify hidden prewarm, then leave Explorer for ≥ 5s to confirm Low-memory resumes without closing an open preview or dropping a draft; verify Space, CLI, and host requests still work.

## Evidence / exceptions

<!-- List automated test runs separately and attach real-desktop verification notes (build, Windows version, outcome) for any checked items above. -->
