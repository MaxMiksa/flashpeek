import { host, mount, View } from "nsh";
import { Editor } from "nsh/base";
import { graphvizSource } from "../graphviz";
import { GraphvizSummary } from "../ui/GraphvizSummary";

mount(() => {
  const raw = host.params.invalid ? "graph {a--}" : 'digraph { Start -> "完成" [URL="https://example.invalid"]; }';
  const {body,graphviz} = graphvizSource(raw,80,!!host.params.partial);
  return <View style={{flex:1,flexDirection:"column"}}>
    <GraphvizSummary graph={graphviz.summary} zh={false} scale={1}/>
    <Editor accessibilityLabel="DOT" style={{flex:1}} value={body} readOnly
      highlighting={false} decorations={graphviz.decorations}/>
  </View>;
});
