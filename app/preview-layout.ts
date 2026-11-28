type Size = { width: number; height: number };
type Document = { body: string; markdown: boolean; lineNumbers: boolean };

export const minWindow: Size = { width: 280, height: 200 };
export const maxImageWindow: Size = { width: 1280, height: 850 };
const documentMin = 400;
const documentMax = 1100;
const imageLimit: Size = { width: 1120, height: 740 };
const displayMargin = 20;
const fallbackWorkArea: Size = { width: 1024, height: 768 };
const headingSizes = [32, 24, 19, 16, 15, 15];

function estimatedWidth(line: string, em: number, mono: boolean, stopAt: number) {
  let units = 0;
  for (const char of line) {
    const c = char.codePointAt(0)!;
    if (c === 9) units += mono ? 2.4 - units % 2.4 : 2;
    else if (c < 32 || c === 0x200d || (c >= 0x300 && c <= 0x36f) || (c >= 0xfe00 && c <= 0xfe0f)) continue;
    else if ((c >= 0x2e80 && c <= 0xa4cf) || (c >= 0xac00 && c <= 0xd7a3) ||
      (c >= 0xf900 && c <= 0xfaff) || (c >= 0xff01 && c <= 0xff60) || c >= 0x1f000) units += mono ? 1.2 : 1;
    else if (mono) units += 0.6;
    else if (" ilI.,!'|:;`".includes(char)) units += 0.3;
    else if ("MWmw@%".includes(char)) units += 0.84;
    else units += c >= 65 && c <= 90 ? 0.68 : 0.56;
    if (units * em >= stopAt) return stopAt;
  }
  return units * em;
}

function initialDocumentWidth(doc: Document, cap: number) {
  // Estimate before opening: one pass over the staged text, without building a
  // second Markdown document, and stop as soon as the current display's cap is met.
  let longest = Math.min(documentMin, cap);
  let fence = "";
  for (let start = 0; start < doc.body.length && longest < cap;) {
    const newline = doc.body.indexOf("\n", start);
    const end = newline < 0 ? doc.body.length : newline;
    let line = doc.body.slice(start, end).trimEnd();
    start = end + 1;
    if (!line) continue;
    let em = doc.markdown ? 15 : 14;
    let mono = !doc.markdown;
    let insets = doc.markdown ? 64 : doc.lineNumbers ? 68 : 36;
    if (doc.markdown) {
      const marker = /^ {0,3}(`{3,}|~{3,})/.exec(line)?.[1];
      if (marker && (!fence || (fence[0] === marker[0] && marker.length >= fence.length &&
          line.trimStart().length === marker.length))) {
        fence = fence ? "" : marker;
        continue;
      }
      if (fence) {
        em = 13;
        mono = true;
        insets += 24;
      } else {
        if (/^ {0,3}\[[^\[\]^]+\]:/.test(line)) continue;
        const heading = /^ {0,3}(#{1,6})\s+/.exec(line);
        if (heading) {
          em = headingSizes[heading[1].length - 1];
          line = line.slice(heading[0].length);
        }
        // Bare URLs are visible; inline destinations and reference IDs are not.
        line = line.replace(/!?\[([^\[\]]*)\](?:\([^()]*\)|\[[^\[\]]*\])/g, "$1");
      }
    }
    longest = Math.max(longest, Math.min(cap, Math.ceil(insets + estimatedWidth(line, em, mono, cap - insets))));
  }
  return longest;
}

export function previewWindowSize(content: Document | Size, available = fallbackWorkArea): Size {
  const width = Math.max(minWindow.width, available.width - 2 * displayMargin);
  const height = Math.max(minWindow.height, available.height - 2 * displayMargin);
  if ("body" in content) {
    return { width: initialDocumentWidth(content, Math.min(width, documentMax)),
      height: Math.min(height, content.markdown ? 650 : 620) };
  }
  const fit = Math.min(Math.min(width, imageLimit.width) / content.width,
    Math.min(height, imageLimit.height) / content.height);
  // Fill the frame at the file's aspect ratio unless the minimum window
  // makes it impossible. The image view still contains the whole picture.
  const minUseful = Math.max(minWindow.width / content.width, minWindow.height / content.height);
  const scale = Math.min(fit, Math.max(1, minUseful));
  return {
    width: Math.max(minWindow.width, Math.round(content.width * scale)),
    height: Math.max(minWindow.height, Math.round(content.height * scale)),
  };
}
