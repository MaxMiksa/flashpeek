import { token } from "nsh";
import { readingLineHeight, type } from "./preview-theme";

// Read these getters inside JSX bindings or a reactive computation, not
// when a module or component first runs. NSH tracks tokens and appearance.
export const palette = {
  get canvas() { return token("background"); },
  get imageCanvas() { return token("preview-media-matte"); },
  get fg() { return token("foreground"); },
  get secondary() { return token("preview-secondary-foreground"); },
  get muted() { return token("muted-foreground"); },
  get line() { return token("border"); },
  get inputEdge() { return token("input"); },
  get outlineGuideActive() { return token("preview-guide-emphasis"); },
  get outlineHalo() { return token("preview-outline-halo"); },
  get link() { return token("preview-link"); },
  get progress() { return token("preview-progress"); },
  get inlineCode() { return token("preview-inline-code"); },
  get codeBlock() { return token("preview-code-panel"); },
  get frosted() { return token("preview-glass-top"); },
  get frostedFade() { return token("preview-glass-bottom"); },
  get glassEdge() { return token("preview-glass-edge"); },
  get floatingControl() { return token("preview-floating-control"); },
  get popup() { return token("popover"); },
  get hover() { return token("preview-hover"); },
  get pressed() { return token("preview-pressed"); },
  get focus() { return token("ring"); },
  get notice() { return token("preview-notice"); },
  get warning() { return token("preview-warning-foreground"); },
  get warningSurface() { return token("preview-warning-surface"); },
  get warningLine() { return token("preview-warning-border"); },
  get selected() { return token("preview-selected"); },
  get transparent() { return token("preview-transparent"); },
};

export const markdownStyles = () => ({
  root:{fontSize:type.body,lineHeight:readingLineHeight,color:palette.fg},
  heading1:{fontSize:type.h1,lineHeight:40},
  heading2:{fontSize:type.h2,lineHeight:32},
  heading3:{fontSize:type.h3,lineHeight:26},
  link:{color:palette.link},
  code:{backgroundColor:palette.inlineCode},
  codeBlock:{backgroundColor:palette.codeBlock,borderColor:palette.line},
});
