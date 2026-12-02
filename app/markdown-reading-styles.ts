import type { TextViewStyles } from "nsh/base";
import { markdownTable, markdownTableInsets, markdownTableText, readingLineHeight, space, type } from "./ui/preview-theme";
import { palette } from "./ui/preview-colors";

export function readingStyles(styles:TextViewStyles, scale:number):TextViewStyles {
  const n = (size:number) => size * scale;
  return {...styles, root:{...styles.root,fontSize:n(type.body),lineHeight:n(readingLineHeight)},
    heading1:{fontSize:n(32),lineHeight:n(40)},heading2:{fontSize:n(24),lineHeight:n(32)},
    heading3:{fontSize:n(19),lineHeight:n(26)},heading4:{fontSize:n(16),lineHeight:n(24)},
    heading5:{fontSize:n(15),lineHeight:n(22)},heading6:{fontSize:n(14),lineHeight:n(21)},
    // Table and header defaults in NSH override the inherited document type.
    table:[styles.table,markdownTableText(scale)],
    tableGrid:[styles.tableGrid,{borderColor:palette.line}],
    tableHead:[styles.tableHead,{backgroundColor:palette.codeBlock}],
    tableCell:[styles.tableCell,{...markdownTableInsets(scale),borderColor:palette.line,
      borderRightWidth:markdownTable.divider,borderBottomWidth:markdownTable.divider}],
    tableHeaderCell:[styles.tableHeaderCell,{...markdownTableText(scale),fontWeight:markdownTable.headerWeight,color:palette.fg}],
    footnotes:[styles.footnotes,{fontSize:n(13),lineHeight:n(13 * 1.6)}],
    footnoteReference:[styles.footnoteReference,{fontSize:n(12)}],
    keyboard:[styles.keyboard,{fontSize:n(13)}], small:[styles.small,{fontSize:n(13)}],
    superscript:[styles.superscript,{fontSize:n(12)}], subscript:[styles.subscript,{fontSize:n(12)}],
    math:[styles.math,{fontSize:n(13)}],
    code:{...styles.code,fontSize:n(13)},
    codeBlock:{...styles.codeBlock,padding:n(space.sm)},
    codeBlockCode:{fontSize:n(13),lineHeight:n(20)}};
}
