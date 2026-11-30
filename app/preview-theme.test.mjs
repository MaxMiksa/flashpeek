import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import test from "node:test";

const {cssVars: {light,dark}} = JSON.parse(readFileSync(new URL("./preview-theme.json",import.meta.url),"utf8"));
const component = (hex,i) => Number.parseInt(hex.slice(i,i + 2),16) / 255;
const rgb = hex => [1,3,5].map(i => component(hex,i));
const linear = n => n <= 0.04045 ? n / 12.92 : ((n + 0.055) / 1.055) ** 2.4;
const luminance = colors => colors.map(linear).reduce((sum,value,i) => sum + value * [0.2126,0.7152,0.0722][i],0);
function contrast(a,b) {
  const [low,high] = [luminance(a),luminance(b)].sort((x,y) => x - y);
  return (high + 0.05) / (low + 0.05);
}

test("theme surfaces and selection stay achromatic, with matching light and dark token sets", () => {
  assert.deepEqual(Object.keys(light).sort(),Object.keys(dark).sort());
  const neutral = ["background","foreground","popover","muted-foreground","border","input",
    "preview-secondary-foreground","preview-guide-emphasis","preview-media-matte","preview-inline-code",
    "preview-code-panel","preview-glass-top","preview-glass-bottom","preview-glass-edge","preview-floating-control",
    "preview-hover","preview-pressed","preview-notice","preview-selected"];
  for (const theme of [light,dark]) {
    for (const key of neutral) {
      const [r,g,b] = rgb(theme[key]);
      assert.ok(r === g && g === b,`${key} must be neutral`);
    }
    assert.notEqual(theme["preview-selected"],theme["preview-hover"]);
    assert.notEqual(theme["preview-selected"],theme.background);
    assert.notEqual(theme["preview-pressed"],theme["preview-selected"]);
  }
});

test("theme text and controls contrast in both modes, including floating chrome over any content", () => {
  for (const [mode,theme] of Object.entries({light,dark})) {
    const readable = (fg,bg,min) => assert.ok(contrast(rgb(theme[fg]),rgb(theme[bg])) >= min,`${mode} ${fg} on ${bg}`);
    for (const bg of ["background","popover","preview-code-panel","preview-hover","preview-selected","preview-pressed","preview-notice"]) {
      readable("foreground",bg,4.5);
      readable("preview-secondary-foreground",bg,4.5);
      readable("ring",bg,3);
    }
    readable("muted-foreground","background",4.5);
    readable("preview-link","background",4.5);
    readable("preview-warning-foreground","preview-warning-surface",4.5);
    readable("preview-progress","preview-media-matte",3);
    readable("input","preview-code-panel",3);
    readable("input","preview-media-matte",3);
    for (const key of ["preview-glass-top","preview-glass-bottom","preview-floating-control"]) {
      const tint = rgb(theme[key]);
      const opacity = component(theme[key],7);
      // White under dark chrome, black under light: these extremes bound any backdrop.
      const combined = tint.map(channel => channel * opacity + (mode === "dark" ? 1 - opacity : 0));
      assert.ok(contrast(rgb(theme.foreground),combined) >= 4.5,`${mode} foreground over ${key}`);
      assert.ok(contrast(rgb(theme["preview-secondary-foreground"]),combined) >= 4.5,`${mode} metadata over ${key}`);
      assert.ok(contrast(rgb(theme.ring),combined) >= 3,`${mode} focus ring over ${key}`);
    }
  }
});
