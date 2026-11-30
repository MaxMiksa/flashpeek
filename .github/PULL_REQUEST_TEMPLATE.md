## What changed

<!-- Describe the user-visible change and how to verify it. Include before/after screenshots for visual changes. -->

## Cross-entry consistency

- [ ] The same file has the same core preview and editing behavior through Explorer/Desktop Space, the CLI, and the [generic host protocol](https://github.com/MaxMiksa/flashpeek/blob/main/docs/host-protocol.md): format support, editability, save mode, and handling of unsaved changes, save failures, and external edits.
- [ ] Any unavoidable platform, permission, or safety difference is documented with its reason and what the user can still do. Protections are not relaxed to make entries match.

## Real Windows desktop checklist

Run the packaged build in an interactive Windows session; CI and headless tests do not replace these checks. Record the build, Windows version, and evidence. Mark untested or not applicable explicitly, with the reason.

- [ ] **Space preview:** Select a real file in Explorer and on the desktop. Open with Space, dismiss with Space/Esc, and switch between files. Confirm Space is not intercepted during rename, in search fields, or in file dialogs.
- [ ] **Theme switching:** With a preview open, switch Windows app appearance light → dark → light without reopening it. Confirm the preview follows app appearance while the tray icon/menu follow Windows system appearance.
- [ ] **Repeated saves:** In one preview, make at least two successive edits and verify each reaches disk. Cover autosave and manual Ctrl+S. Check that an unsaved draft, a save failure, and an external edit are not silently discarded or overwritten.
- [ ] **Smart residency:** Enable Smart. Foreground a visible Explorer window and verify hidden prewarm; leave Explorer for at least five seconds and verify the Low-memory policy resumes without closing a preview or discarding a draft. Confirm Space, CLI, and host requests still work.

**Evidence / exceptions:**

<!-- List automated checks separately and attach real-desktop results here. -->
