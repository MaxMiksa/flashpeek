type Size = { width: number; height: number };

export const minWindow: Size = { width: 280, height: 200 };
const maxWindow: Size = { width: 1280, height: 850 };
const readingSize: Size = { width: 660, height: 650 };
const sourceSize: Size = { width: 820, height: 620 };
const imageLimit: Size = { width: 1120, height: 740 };
const displayMargin = 20;
const fallbackWorkArea: Size = { width: 1024, height: 768 };

export function previewWindowSize(kind: "reading" | "source" | Size, available = fallbackWorkArea): Size {
  const width = Math.max(minWindow.width, Math.min(maxWindow.width, available.width - 2 * displayMargin));
  const height = Math.max(minWindow.height, Math.min(maxWindow.height, available.height - 2 * displayMargin));
  let size: Size;
  if (typeof kind === "string") {
    const desired = kind === "reading" ? readingSize : sourceSize;
    size = { width: Math.min(width, desired.width), height: Math.min(height, desired.height) };
  } else {
    const fit = Math.min(Math.min(width, imageLimit.width) / kind.width,
      Math.min(height, imageLimit.height) / kind.height);
    // Fill the frame at the file's aspect ratio unless the minimum window
    // makes it impossible. The image view still contains the whole picture.
    const minUseful = Math.max(minWindow.width / kind.width, minWindow.height / kind.height);
    const scale = Math.min(fit, Math.max(1, minUseful));
    size = {
      width: Math.max(minWindow.width, Math.round(kind.width * scale)),
      height: Math.max(minWindow.height, Math.round(kind.height * scale)),
    };
  }
  return size;
}
