export const space = { xs: 4, sm: 8, md: 12, lg: 16, xl: 24, reading: 44 };
export const radius = { control: 6 };
export const type = { small: 12, chrome: 13, body: 15, h3: 19, h2: 24, h1: 32 };
export const readingLineHeight = 24;
export const markdownTable = { fontSize: type.body, lineHeight: readingLineHeight,
  paddingX: space.sm, paddingY: space.xs, divider: 1, headerWeight: "600" } as const;
export const markdownTableText = (scale:number) => ({
  fontSize: markdownTable.fontSize * scale, lineHeight: markdownTable.lineHeight * scale,
});
export const markdownTableInsets = (scale:number) => ({
  paddingHorizontal: markdownTable.paddingX * scale, paddingVertical: markdownTable.paddingY * scale,
});
export const chrome = { height: 44, control: 30, blur: 15 };
export const outline = { dot: 5, halo: 16, guideWidth: 1 };
export const motion = { reveal: 170, hide: 125, resize: 135, frameMargin: 34, grace: 160,
  easeIn: "ease-in", easeOut: "ease-out" } as const;
export const shortcuts = {
  edit: { key: "mod+e", label: "Ctrl+E" },
  file: { key: "mod+shift+o", label: "Ctrl+Shift+O" },
  autoHide: { key: "mod+shift+h", label: "Ctrl+Shift+H" },
  pin: { key: "mod+shift+t", label: "Ctrl+Shift+T" },
  fullScreen: { key: "alt+enter", label: "Alt+Enter" },
} as const;
