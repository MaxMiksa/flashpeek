# Preview window

The Windows preview is a temporary, self-contained surface for one item, not a workspace. It uses the same shell and core behavior across Explorer, the desktop, CLI, and external hosts, without falling back to external preview apps. On opening, the window takes at most two thirds of its display's width and height, within the usable area. A short document opens compactly; body text favors a readable line length, while code and tables can use the full opening width. Height follows the estimated wrapped content, with scrolling once the window fills. A picture keeps its aspect ratio and is never stretched or cropped. The opening limits do not cap manual resizing; text fills the available width, and switching between preview and edit does not resize the window.

When a selected local file is unsupported, exceeds current preview limits, or fails to decode or load, Preview opens a compact status view instead of disappearing silently or handing off to another previewer. The status view shows the file name, size, clear reason, and the standard Open or Locate action, and dismisses with Esc or Space like any other preview. Non-item targets in Explorer and the desktop (search boxes, rename fields, file dialogs) do not intercept Space. Unsaved edits still block replacement with clear draft feedback rather than discarding changes.

The default view has no title row in the layout. Direct actions and the system close button stay reachable. Moving the pointer into the upper quarter reveals a tinted, blurred overlay with the file name and size without moving the content or the actions. The action icons show their names and shortcuts on hover and keyboard focus. The pin toggles the shared, saved preference for keeping the overlay visible. Save and conflict feedback does not depend on it.

Use near-black surfaces, readable cool neutrals, and a restrained warning color. File actions use small outline glyphs, square hit areas, and visible keyboard focus. The system owns window snapping, borders, and the close button. The expanded title area is draggable; the same content-aware sizing applies regardless of entry point.

When a Markdown outline is available, its toggle sits beside the file size in the top bar. It follows the bar’s visibility; the outline pane and document keep their existing layout.

## Motion

- Top overlay: translate vertically, with a short ease-out on reveal and a quicker ease-in on hide. The slide reverses from its current position; the hidden bar does not take input. Its blur and metadata are mounted only while shown or exiting; the effect samples the existing scene, without a separate image decode. A pinned bar needs no pointer tracking.
- Controls: small hover and pressed color washes, with no movement. The tooltip, Markdown mode icon and pin state update immediately. Focus is indicated by an outline, not by motion.
- File replacement and window sizing happen together, without a loading or resize tween. Markdown preview/editor swaps and save feedback are immediate so the caret and the result of a save are not delayed. Dragging and resizing are native. No continuous motion or sound.
- Reduced motion: no slide or fade. The overlay and the controls stay in exactly the same places.
