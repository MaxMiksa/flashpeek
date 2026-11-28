# Preview window

The Windows preview is a temporary surface for one file, not a workspace. It uses the same shell for Explorer, the desktop, and Better-Codex. A document opens at a readable width and scrolls; a picture opens at its own aspect ratio when it fits the screen and the window's minimum size. Images are never stretched or cropped to fit. Switching a document to editing does not resize the window.

The default view has no title row in the layout. The menu and system close button stay reachable. Moving the pointer into the upper quarter reveals a single tinted, blurred overlay with the file name, size, and locate/open shortcut. It does not move the content. The overlay stays up while its menu is open or the top action has focus. The menu also provides the file action, Markdown mode, and the shared, saved preference for keeping the overlay visible. Save and conflict feedback does not depend on it.

Use near-black surfaces, readable cool neutrals, and a restrained warning color. File actions use small outline glyphs, square hit areas, and visible keyboard focus. The system owns window snapping, borders, and the close button. The expanded title area is draggable; the same content-aware sizing applies regardless of entry point.

## Motion

- Top overlay: translate vertically, with a short ease-out on reveal and a quicker ease-in on hide. The slide reverses from its current position; the hidden bar does not take input. Its blur and contents are mounted only for reveal and exit; the effect samples the existing scene, without a separate image decode. A pinned bar needs no pointer tracking.
- Menu: a short fade and a small translation from the trigger. Checkmarks and the Markdown mode label update immediately so they read correctly on the next opening.
- Controls: small hover and pressed color washes, with no movement. Focus is indicated by an outline, not by motion.
- File replacement and window sizing happen together, without a loading or resize tween. Markdown preview/editor swaps and save feedback are immediate so the caret and the result of a save are not delayed. Dragging and resizing are native. No continuous motion or sound.
- Reduced motion: no slide or fade. The overlay and menu stay in exactly the same places.
