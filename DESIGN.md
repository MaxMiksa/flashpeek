# Preview window

The Windows preview is a temporary surface for one file, not a workspace. It uses the same shell for Explorer, the desktop, and Better-Codex. A document's initial width follows its text within the opening limits and the display's usable area. Its text fills the available window width, with side insets but no separate column cap. A picture opens at its own aspect ratio when it fits the screen and the window's minimum size; it is never stretched or cropped to fit. Switching a document to editing does not resize the window.

The default view has no title row in the layout. Direct actions and the system close button stay reachable. Moving the pointer into the upper quarter reveals a tinted, blurred overlay with the file name and size without moving the content or the actions. The action icons show their names and shortcuts on hover and keyboard focus. The pin toggles the shared, saved preference for keeping the overlay visible. Save and conflict feedback does not depend on it.

Use near-black surfaces, readable cool neutrals, and a restrained warning color. File actions use small outline glyphs, square hit areas, and visible keyboard focus. The system owns window snapping, borders, and the close button. The expanded title area is draggable; the same content-aware sizing applies regardless of entry point.

## Motion

- Top overlay: translate vertically, with a short ease-out on reveal and a quicker ease-in on hide. The slide reverses from its current position; the hidden bar does not take input. Its blur and metadata are mounted only while shown or exiting; the effect samples the existing scene, without a separate image decode. A pinned bar needs no pointer tracking.
- Controls: small hover and pressed color washes, with no movement. The tooltip, Markdown mode icon and pin state update immediately. Focus is indicated by an outline, not by motion.
- File replacement and window sizing happen together, without a loading or resize tween. Markdown preview/editor swaps and save feedback are immediate so the caret and the result of a save are not delayed. Dragging and resizing are native. No continuous motion or sound.
- Reduced motion: no slide or fade. The overlay and the controls stay in exactly the same places.
