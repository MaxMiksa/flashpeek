# FlashPeek Design Specification

## 1. Window & sizing

- **Single-item surface:** FlashPeek is a temporary, self-contained preview surface for one item, not a workspace. It uses the same shell and core behavior across Explorer, the desktop, CLI, and external hosts, without falling back to external preview apps.
- **Opening bounds:** On open, the window takes at most **80%** of its display's width and height and stays within the usable area. The same content-aware sizing applies regardless of entry point.
- **Content-aware sizing:** Short documents open compactly; body text favors a readable line length, while code and tables can use the full opening width. Height follows estimated wrapped content, scrolling once the window fills. Pictures keep their aspect ratio and are never stretched.
- **Manual resize & mode transitions:** Opening limits do not cap manual resizing. Text fills the available width, and switching between preview and edit does not resize the window.
- **Full screen & zoom:** The full-screen control beside Close and `Alt+Enter` toggle full screen and restore the previous window bounds. Zoom changes only the content in both regular and full-screen modes. Dismissing a preview resets its window mode before a later open.
- **Native chrome:** The system owns window snapping, borders, and the close button. The expanded title area is draggable.

## 2. Unsupported states & safety boundaries

- **Compact status view:** When a selected local file is unsupported, exceeds current preview limits, or fails to decode or load, FlashPeek opens a compact status view instead of disappearing silently or handing off to another previewer. It shows the file name, size, clear reason, and standard Open / Locate actions, and dismisses with `Esc` or `Space`.
- **Safe Space interception:** Non-item targets in Explorer and the desktop (search boxes, rename fields, file dialogs) never intercept `Space`.
- **Unsaved-edit protection:** Unsaved edits block file replacement and navigation with clear draft feedback rather than discarding changes.

## 3. Top overlay, theme & controls

- **Auto-hidden top overlay:** The default view has no title row in the layout; direct actions and the system close button stay reachable. Moving the pointer into the upper quarter reveals a tinted, blurred overlay with the file name and size without moving the content or actions.
- **Action cues & pinning:** Action icons show names and shortcuts on hover and keyboard focus. The pin toggles the shared, saved preference for keeping the overlay visible. Save and conflict feedback never depend on the overlay.
- **Theme pairing:** Use neutral grayscale surfaces with dark text in light mode and light text in dark mode. The preview follows Windows' **app theme** live; the tray icon and tray menu follow Windows' **system (taskbar) theme**.
- **Color tokens & contrast:** Preview colors live in `app/preview-theme.json`; the separate Win32 tray keeps its own paired palette. Use blue sparingly for links, progress, focus, and status markers, and amber only for warnings. Keep media and document pixels in their original colors. The floating title bar uses a tinted scrim so labels stay readable over light and dark content.
- **Selection & focus:** Selected rows pair a neutral fill with another cue (such as heavier text); keyboard focus has its own visible ring. File actions use small outline glyphs, square hit areas, and visible keyboard focus.

## 4. Markdown outline & tables

- **Outline rail:** When available, the outline toggle sits beside the file size in the top bar and follows the bar's visibility. It opens with all branches expanded. Branch guides occupy descendant rows only, with equal clearance above and below each dot. Clicking a dot folds only that branch without scrolling the document; clicking a title jumps to the heading. Hiding the outline does not reset branch state while the same preview stays open.
- **Markdown tables:** Treat tables as reading content, not spreadsheets. Use the document body size (**15pt** at default zoom) in both regular and tall tables, with semibold headers on a subtle contrasting surface and uniform cell insets. Fit columns to text instead of stretching the grid, honor explicit line breaks, and scale text, spacing, and column widths together.
- **Table scrolling:** Expand normal tables inline. Only unusually tall tables get their own vertical scroll (keeping headers visible and recycling body rows); when legible columns cannot fit side by side, allow horizontal scrolling without edge bounce.

## 5. Multi-selection, SQLite & Notebooks

- **Explorer multi-selection:** The top bar offers Previous / Next controls and shows the current position. Arrows wrap in Explorer order starting at the focused selected item. Where the preview uses arrows for its own content, use `Alt+Left` / `Alt+Right` or the buttons. Editing retains its keyboard shortcuts, and an unsaved draft blocks switching.
- **SQLite:** Reuses the worksheet table and navigation layout—a neutral table-name rail for multiple tables, a fixed header for column names and declared types, and a status line for read-only and preview limits. Open the first ordinary table by name and load others only when selected. The focused rail supports `Up`/`Down` and `Home`/`End`. Render cells as plain text, use a byte-count placeholder for binary values, and keep headers on empty tables.
- **Notebooks:** Cells reuse the neutral Markdown and code surfaces inside the existing preview. Keep the read-only/partial status above the scrolling cells, with outputs following their input and no run, edit, or link actions.

## 6. Motion & reduced motion

- **Folder previews:** Render entries immediately. Keep summary and unknown sizes blank until results arrive without cycling through sorting/counting messages. Mark measured lower bounds with `≥`, never as exact sizes. Keep final errors and retry actions visible.
- **Archive catalog:** Scrolling near the end appends rows in place without moving visible rows or animating the list. Existing footer controls show loading and retry in place; sorted and searched views stay on the loaded range until explicitly extended.
- **Top overlay:** Translate vertically with a short ease-out on reveal and a quicker ease-in on hide; reverse from the current position, and ignore input while hidden. Mount blur and metadata only while shown or exiting, sampling the existing scene without a separate image decode. A pinned bar needs no pointer tracking.
- **Controls & selection:** Use small hover and pressed color washes with no movement. Tooltips, Markdown mode icons, and pin state update immediately. Focus is indicated by an outline, not motion. Explorer navigation buttons reuse the same washes and focus ring; rejected switches stay on the current item with immediate feedback and no transition.
- **SQLite & Notebooks:** SQLite table selection uses standard washes and focus outlines; loading, failure, and next tables replace the grid in place from the first row without moving the rail or animating rows. Notebook cells and images appear without animations in either motion setting.
- **Outline branches:** Chevron direction, affected rows, and connectors update together without height tweens that shift click targets. Clicking a title keeps existing document scroll (jumping directly with reduced motion). Automatic outlines start at final width without resize tweens; manual toggles retain existing window resize behavior.
- **Window, view & reload transitions:** File replacement and window sizing happen together without loading or resize tweens. Markdown preview/editor swaps preserve the visible passage without animating through the document; save feedback is immediate. Full screen uses system window mode with no resize tween (toolbar glyph and accessible name update immediately; preview stays mounted). Zoom reflows content in place without window motion, confirmed by the percentage indicator. Dragging and resizing are native; no continuous motion or sound.
- **Reloading the same file:** Keep window bounds and restore reading/viewing position where possible without animating. Manual retry shows progress; if still unreadable, keep the last preview and offer another retry. Files opened read-only through a directory link reload only the same resolved path. External-change warnings reuse the docked save notice (no modal interrupting typing). Updated media keeps its position and stays paused.
- **Reduced motion:** No slide or fade; the overlay and controls stay in the exact same places.

## 7. Windows app icon

- Keep the original transparent **Eye Scan** glyph.
- Windows' **system theme** (not app theme) chooses the ink: dark on light, light on dark.
- The tray and FlashPeek shortcuts read the same active icon file; pin the FlashPeek shortcut rather than the executable to keep the themed icon.
- A running tray refreshes the shared icon on theme changes; without it, setup and the next app launch synchronize it. Embedded executable icons serve as a fixed fallback.

## 8. Native preview fidelity

- The native preview uses [compiled design tokens](native/theme/design-tokens.json). The 44 DIP top bar keeps identity and file details together and reserves a single pin for Always on Top (`Ctrl+Shift+T`). `Ctrl+Shift+B` toggles toolbar auto-hide separately. Image and PDF controls use a 38 DIP capsule, not a full-width toolbar.
- Native Markdown uses a readable content column and a compact outline. Common README HTML is rendered as inert text, emphasis, code, line breaks, or badge labels; image tags never cause network requests.
- Use the [Markdown fidelity fixture](native/theme/fixtures/Markdown%20fidelity.md) to check the outline, badges, task markers, code card, and table together. With `scripts/Compare-Mockup.ps1`, use `-LiveOutputPath` to save just the preview pane and `-SettleMilliseconds` to give asynchronous surfaces such as PDF thumbnails time to render. Pixel metrics include differences in content, window framing, and wallpaper, so compare the controls visually as well.
