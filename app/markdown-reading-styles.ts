import type { TextViewStyles } from "nsh/base";
import { space } from "./ui/preview-theme";

export function readingStyles(styles:TextViewStyles, scale:number):TextViewStyles {
  const n = (size:number) => size * scale;
  return {...styles, root:{...styles.root,fontSize:n(15),lineHeight:n(24)},
    heading1:{fontSize:n(32),lineHeight:n(40)},heading2:{fontSize:n(24),lineHeight:n(32)},
    heading3:{fontSize:n(19),lineHeight:n(26)},heading4:{fontSize:n(16),lineHeight:n(24)},
    heading5:{fontSize:n(15),lineHeight:n(22)},heading6:{fontSize:n(14),lineHeight:n(21)},
    // NSH 0.7.2 sets absolute type on these parts, after the root's inherited size.
    table:[styles.table,{fontSize:n(14),lineHeight:n(14 * 1.55)}],
    tableHeaderCell:[styles.tableHeaderCell,{fontSize:n(13)}],
    footnotes:[styles.footnotes,{fontSize:n(13),lineHeight:n(13 * 1.6)}],
    footnoteReference:[styles.footnoteReference,{fontSize:n(12)}],
    keyboard:[styles.keyboard,{fontSize:n(13)}], small:[styles.small,{fontSize:n(13)}],
    superscript:[styles.superscript,{fontSize:n(12)}], subscript:[styles.subscript,{fontSize:n(12)}],
    math:[styles.math,{fontSize:n(13)}],
    code:{...styles.code,fontSize:n(13)},
    codeBlock:{...styles.codeBlock,padding:n(space.sm)},
    codeBlockCode:{fontSize:n(13),lineHeight:n(20)}};
}
