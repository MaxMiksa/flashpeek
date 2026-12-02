import { computed, Image, List, Text, View } from "nsh";
import { TextView } from "nsh/base";
import type { Notebook, NotebookOutput } from "../notebook-preview";
import { markdownStyles, palette } from "./preview-colors";
import { space, type } from "./preview-theme";
import { hasTableBreak, parseMarkdownTables } from "../markdown-table-breaks";
import { readingStyles } from "../markdown-reading-styles";
import { canParseMarkdownForSearch } from "../markdown-preview-plan";

const markdown = {html:false,images:false,links:false,math:false,mdx:false};

function NotebookMarkdown(props:{source:string; scale:number}) {
  // List slots are recycled. Parse by source only, never on zoom/theme changes.
  const safe = computed(() => canParseMarkdownForSearch(props.source));
  const document = computed(() => safe() && hasTableBreak(props.source) ? parseMarkdownTables(props.source,markdown) : undefined);
  return <>{() => safe() ? <TextView markdown={document() ? undefined : props.source} document={document()}
    options={markdown} links="report" selectable styles={readingStyles(markdownStyles(),props.scale)}/> :
    <Text style={{fontSize:type.body * props.scale,color:palette.fg}}>{props.source}</Text>}</>;
}

export function NotebookPreview(props:{book:Notebook; zh:boolean; scale:number; headerInset:number}) {
  const {book,zh} = props;
  const status = [zh ? "Notebook · 只读" : "Notebook · Read-only",
    zh ? `${book.cells.length}/${book.total} 个单元格` : `${book.cells.length}/${book.total} cells`,
    book.limited && (zh ? "部分内容因上限被截断" : "Preview limits reached"),
    book.skipped && (zh ? "已省略不支持的内容" : "Unsupported content omitted")].filter(Boolean).join(" · ");
  const n = (v:number) => v * props.scale;
  function output(o:NotebookOutput) {
    if (o.kind === "image") return <Image src={o.src} accessibilityLabel={zh ? "输出图片" : "Output image"} fadeDuration={0}
      style={{width:n(o.width),maxWidth:"100%",height:n(Math.min(300,o.height)),objectFit:"contain"}}/>;
    const label = o.kind === "error" ? (zh ? "错误" : "Error") : o.kind === "text" ? (zh ? "输出" : "Output") : o.kind;
    return <View style={{borderLeftWidth:2,borderColor:palette.line,paddingLeft:space.sm}}>
      <Text style={{color:palette.secondary,fontSize:n(type.chrome)}}>{label}</Text>
      <Text style={{color:palette.fg,fontSize:n(type.body),fontFamily:"Consolas"}}>{o.text}</Text>
    </View>;
  }
  return <View style={{flex:1,minHeight:0,paddingTop:props.headerInset}}>
    <Text style={{padding:space.sm,color:palette.fg,fontSize:n(type.chrome),borderBottomWidth:1,borderColor:palette.line}}>{status}</Text>
    <List each={book.cells} keyExtractor={(_,i) => String(i)} estimatedItemSize={n(110)}
      style={{flex:1}} empty={() => <Text style={{padding:space.lg,color:palette.fg}}>{zh ? "没有可预览的单元格。" : "No cells to preview."}</Text>}>
      {cell => <View selectable style={{padding:space.md,gap:space.sm,borderBottomWidth:1,borderColor:palette.line}}>
        <Text style={{color:palette.secondary,fontSize:n(type.chrome)}}>{cell().kind === "markdown" ? "Markdown" :
          [zh ? "代码" : "Code",book.language || (zh ? "未知语言" : "Unknown language"),`In [${cell().count ?? " "}]`].join(" · ")}</Text>
        {cell().kind === "markdown" ? <NotebookMarkdown source={cell().source} scale={props.scale}/> :
          <Text style={{padding:space.sm,color:palette.fg,backgroundColor:palette.codeBlock,
            fontSize:n(type.body),fontFamily:"Consolas"}}>{cell().source}</Text>}
        {cell().outputs.map(output)}
      </View>}
    </List>
  </View>;
}
