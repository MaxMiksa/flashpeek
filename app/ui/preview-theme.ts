export const palette = {
  canvas: "#151617",
  imageCanvas: "#101112",
  fg: "#f4f4f5",
  secondary: "#d2d2d6",
  muted: "#aeb0b7",
  line: "#393b40",
  outlineGuide: "#393b40",
  outlineGuideActive: "#8e98a6",
  outlineHalo: "#aeb0b740",
  outlineHover: "#41434980",
  link: "#91d7cf",
  inlineCode: "#26282c",
  codeBlock: "#1d1f22",
  frosted: "#17181bd1",
  frostedFade: "#17181b8f",
  glassEdge: "#ffffff24",
  floatingControl: "#151619cf",
  popup: "#25262a",
  hover: "#414349",
  pressed: "#52555c",
  focus: "#a5caff",
  notice: "#26282c",
  warning: "#ffdc9e",
  warningSurface: "#332a1c",
  warningLine: "#6d5634",
  selected: "#304744",
  highlight: "#373225",
  transparent: "#00000000",
};

export const space = { xs: 4, sm: 8, md: 12, lg: 16, xl: 24, reading: 44 };
export const radius = { control: 6 };
export const type = { small: 12, chrome: 13, body: 15, h3: 19, h2: 24, h1: 32 };
export const chrome = { height: 44, control: 30, blur: 15 };
export const outline = { dot: 5, halo: 16, guideWidth: 1, guideGap: 3.5 };
export const motion = { reveal: 170, hide: 125, resize: 135, frameMargin: 34, grace: 160,
  easeIn: "ease-in", easeOut: "ease-out" } as const;
export const shortcuts = {
  edit: { key: "mod+e", label: "Ctrl+E" },
  file: { key: "mod+shift+o", label: "Ctrl+Shift+O" },
  autoHide: { key: "mod+shift+h", label: "Ctrl+Shift+H" },
  pin: { key: "mod+shift+t", label: "Ctrl+Shift+T" },
} as const;

export const markdownStyles = {
  root:{fontSize:type.body,lineHeight:24,color:palette.fg},
  heading1:{fontSize:type.h1,lineHeight:40},
  heading2:{fontSize:type.h2,lineHeight:32},
  heading3:{fontSize:type.h3,lineHeight:26},
  link:{color:palette.link},
  code:{backgroundColor:palette.inlineCode},
  codeBlock:{backgroundColor:palette.codeBlock,borderColor:palette.line},
};
