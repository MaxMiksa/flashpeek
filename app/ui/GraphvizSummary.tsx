import { Text, View } from "nsh";
import type { GraphvizResult } from "../graphviz";
import { palette } from "./preview-colors";
import { space, type } from "./preview-theme";

export function GraphvizSummary(props:{graph:GraphvizResult; zh:boolean; scale:number}) {
  const graph = props.graph;
  const scaled = (value:number) => value * props.scale;
  return <View selectable style={{paddingHorizontal:space.lg,paddingVertical:space.sm,gap:space.xs,
    borderBottomWidth:1,borderColor:palette.line,backgroundColor:palette.codeBlock}}>
    <Text style={{fontSize:scaled(type.body),fontWeight:"600",color:palette.fg}}>
      {graph.ok ? [graph.directed ? (props.zh ? "有向图" : "Directed graph") : (props.zh ? "无向图" : "Undirected graph"),
        graph.strict ? "strict" : null, props.zh ? `${graph.nodeCount} 个节点 · ${graph.edgeCount} 条边` :
          `Nodes: ${graph.nodeCount} · Edges: ${graph.edgeCount}`].filter(Boolean).join(" · ") : "Graphviz"}
    </Text>
    {graph.ok && graph.relations.length ? <Text style={{fontFamily:"Consolas",fontSize:scaled(type.chrome),
      numberOfLines:2,color:palette.secondary}}>{graph.relations.join("   ·   ")}</Text> : null}
    <Text style={{fontSize:scaled(type.chrome),color:palette.secondary}}>
      {graph.ok ? (props.zh ? "DOT 源码 · 只读" : "DOT source · Read-only") : graph.reason === "limit" ?
        (props.zh ? "超出结构摘要上限，仅显示只读源码片段。" : "Summary limit reached. Showing a read-only source excerpt.") :
        (props.zh ? "DOT 语法无效或暂不支持，仅显示只读源码。" : "Invalid or unsupported DOT syntax. Showing read-only source.")}
    </Text>
  </View>;
}
