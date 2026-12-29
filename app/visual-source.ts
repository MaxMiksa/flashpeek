// Accept a deliberately inert subset. Never pass original SVG markup to the
// native renderer: no CSS, declarations, entities, scripts, external resources,
// use/foreignObject, animation, event attributes, or unbounded element nesting.
const shapes = new Set("svg g path rect circle ellipse line polyline polygon defs linearGradient radialGradient stop title desc".split(" "));
const numeric = new Set(("x y x1 y1 x2 y2 cx cy fx fy fr rx ry r width height opacity fill-opacity stroke-opacity " +
  "stroke-width stroke-miterlimit stroke-dashoffset stop-opacity offset").split(" "));
const numbers = /^[+\-.0-9eE,% \t\r\n]+$/;
const paint = /^(?:#[0-9a-f]{3,8}|[a-z]{1,24}|(?:rgb|rgba)\([+\-.0-9,% ]+\)|url\(#[A-Za-z_][\w.-]{0,79}\))$/i;
function safeAttribute(key: string, value: string) {
  if (key === "xmlns") return value === "http://www.w3.org/2000/svg";
  if (key === "id") return /^[A-Za-z_][\w.-]{0,79}$/.test(value);
  if (key === "d") return /^[MmZzLlHhVvCcSsQqTtAaEe+\-.0-9,\s]+$/.test(value);
  if (["fill", "stroke", "stop-color", "color"].includes(key)) return paint.test(value);
  if (numeric.has(key) || ["viewBox","points","stroke-dasharray"].includes(key)) return numbers.test(value) ||
    (numeric.has(key) && /^[+\-.0-9eE]+px$/.test(value)) || key === "stroke-dasharray" && value === "none";
  if (key === "transform" || key === "gradientTransform")
    return /^(?:\s*(?:matrix|translate|scale|rotate|skewX|skewY)\([+\-.0-9eE,\s]+\))+\s*$/.test(value);
  return ({
    "fill-rule":/^(?:nonzero|evenodd)$/,
    "stroke-linecap":/^(?:butt|round|square)$/,
    "stroke-linejoin":/^(?:miter|round|bevel)$/,
    gradientUnits:/^(?:userSpaceOnUse|objectBoundingBox)$/,
    spreadMethod:/^(?:pad|reflect|repeat)$/,
    preserveAspectRatio:/^(?:none|x(?:Min|Mid|Max)Y(?:Min|Mid|Max)(?: (?:meet|slice))?)$/,
  } as Record<string, RegExp>)[key]?.test?.(value) === true;
}

export function inertSvg(raw: string) {
  if (!raw || raw.length > 2 * 1024 * 1024) return;
  const body = raw.replace(/^\uFEFF/, "")
    .replace(/^\s*<\?xml\s+version=["']1\.0["'](?:\s+encoding=["']UTF-8["'])?\s*\?>/i, "");
  const stack: string[] = [];
  let root = false, cursor = 0, markup = "", count = 0;
  let dimensions: {width:number;height:number} | undefined;
  while (cursor < body.length) {
    const start = body.indexOf("<", cursor);
    const plain = body.slice(cursor, start < 0 ? undefined : start);
    if (plain.trim() && !["title","desc"].includes(stack[stack.length - 1])) return;
    if (start < 0) break;
    if (body.startsWith("<!--", start)) {
      const end = body.indexOf("-->", start + 4);
      if (end < 0) return;
      cursor = end + 3; continue;
    }
    const end = body.indexOf(">", start + 1);
    if (end < 0) return;
    cursor = end + 1;
    const parsed = /^(\/?)([A-Za-z][A-Za-z0-9]*)(?=\s|\/?$)([\s\S]*)$/.exec(body.slice(start + 1, end));
    if (!parsed) return;
    const [,closing, tag, tail] = parsed;
    if (!shapes.has(tag) || (!closing && ++count > 32768)) return;
    if (closing) {
      if (tail.trim() || stack.pop() !== tag) return;
      if (tag !== "title" && tag !== "desc") markup += "</" + tag + ">";
      continue;
    }
    if (stack.length >= 48 || (tag === "svg") !== !stack.length || (!stack.length && root) ||
        ["title","desc"].includes(stack[stack.length - 1])) return;
    const lone = tail.endsWith("/");
    const attrs = new Map<string, string>();
    let remaining = lone ? tail.slice(0, -1) : tail;
    while (remaining.trim()) {
      const attr = /^\s+([A-Za-z][A-Za-z0-9-]*)\s*=\s*(?:"([^"<>]*?)"|'([^'<>]*?)')/.exec(remaining);
      if (!attr) return;
      const key = attr[1], value = attr[2] ?? attr[3];
      if (attrs.has(key) || key === "xmlns" && tag !== "svg" || !safeAttribute(key, value)) return;
      attrs.set(key, value);
      remaining = remaining.slice(attr[0].length);
    }
    if (tag === "svg") {
      root = true;
      const box = attrs.get("viewBox")?.trim().split(/[\s,]+/).map(Number);
      const width = Number(attrs.get("width")?.replace(/px$/, "")), height = Number(attrs.get("height")?.replace(/px$/, ""));
      const w = width > 0 && height > 0 ? width : box?.length === 4 ? box[2] : 300;
      const h = width > 0 && height > 0 ? height : box?.length === 4 ? box[3] : 150;
      if (!(w > 0 && h > 0 && Number.isFinite(w + h)) || Math.max(w / h, h / w) > 2048) return;
      const fit = Math.min(1, 1600 / Math.max(w, h));
      dimensions = {width:Math.max(1, Math.round(w * fit)), height:Math.max(1, Math.round(h * fit))};
      attrs.set("xmlns", "http://www.w3.org/2000/svg");
      if (!attrs.has("viewBox")) attrs.set("viewBox", "0 0 " + w + " " + h);
      attrs.set("width", String(dimensions.width));
      attrs.set("height", String(dimensions.height));
    }
    if (tag !== "title" && tag !== "desc") markup += "<" + tag +
      [...attrs].map(([key,value]) => ' ' + key + '="' + value + '"').join("") + (lone ? "/>" : ">");
    if (!lone) stack.push(tag);
  }
  if (root && !stack.length && dimensions) return {...dimensions, src:"data:image/svg+xml," + encodeURIComponent(markup)};
}
