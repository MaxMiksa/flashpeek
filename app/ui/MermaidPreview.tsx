import { Image, Scroll, Text, View } from "nsh";
import { parseMermaid } from "../markdown-rich";
import type { Diagram } from "../markdown-rich";
import { radius, space } from "./preview-theme";
import { palette } from "./preview-colors";

type Mark = {label:string; x:number; y:number; w:number; h:number; shape?:Diagram["nodes"][number]["shape"]};

function drawing(diagram:Diagram) {
  const marks:Mark[] = [], paths:string[] = [];
  const nodes = new Map<string,Mark>();
  const sequence = diagram.kind === "sequence";
  const horizontal = !sequence && (diagram.direction === "LR" || diagram.direction === "RL");
  const reverse = diagram.direction === "BT" || diagram.direction === "RL";
  const panel = {width:0,height:0};
  const place = (id:string, mark:Mark) => { nodes.set(id,mark); marks.push(mark); };
  if (sequence) {
    panel.width = (diagram.nodes.length + 1) * 146;
    panel.height = 76 + diagram.edges.length * 50;
    diagram.nodes.forEach((node, i) => {
      const x = 70 + i * 146;
      place(node.id,{label:node.label,x,y:12,w:128,h:36,shape:"box"});
      paths.push(`<path d="M${x + 64},48 V${panel.height - 8}" stroke-dasharray="4 4"/>`);
    });
  } else {
    // Layer a DAG in reading order. Cycles remain edges; they route around
    // their own nodes instead of adding unbounded ranks.
    const rank = new Map(diagram.nodes.map(node => [node.id,0]));
    const degree = new Map(rank);
    for (const edge of diagram.edges) degree.set(edge.to,degree.get(edge.to)! + 1);
    const queue = [...degree].filter(([,n]) => n === 0).map(([id]) => id);
    for (let i = 0; i < queue.length; i++) {
      for (const edge of diagram.edges) if (edge.from === queue[i]) {
        rank.set(edge.to,Math.max(rank.get(edge.to)!,rank.get(edge.from)! + 1));
        degree.set(edge.to,degree.get(edge.to)! - 1);
        if (degree.get(edge.to) === 0) queue.push(edge.to);
      }
    }
    const max = Math.max(...rank.values());
    const groups:Diagram["nodes"][] = Array.from({length:max + 1},() => []);
    for (const node of diagram.nodes) groups[reverse ? max - rank.get(node.id)! : rank.get(node.id)!].push(node);
    const span = Math.max(...groups.map(group => group.length));
    panel.width = (horizontal ? groups.length : span) * 188 + 16;
    panel.height = (horizontal ? span : groups.length) * 102 + 16;
    groups.forEach((group, layer) => group.forEach((node,index) => {
      const cross = index + (span - group.length) / 2;
      place(node.id,{...node,x:34 + (horizontal ? layer : cross) * 188,
        y:33 + (horizontal ? cross : layer) * 102,w:136,h:48});
    }));
  }
  diagram.edges.forEach((edge,i) => {
    const a = nodes.get(edge.from)!, b = nodes.get(edge.to)!;
    const ax = a.x + a.w / 2, ay = a.y + a.h / 2, bx = b.x + b.w / 2, by = b.y + b.h / 2;
    let points:number[][], labelX:number, labelY:number;
    if (sequence) {
      const y = 78 + i * 50;
      points = a === b ? [[ax,y],[ax+48,y],[ax+48,y+19],[ax,y+19]] : [[ax,y],[bx,y]];
      labelX = a === b ? ax + 24 : (ax + bx) / 2; labelY = y - 20;
    } else if (a === b) {
      points = [[ax, a.y],[ax,a.y-15],[a.x+a.w+13,a.y-15],[a.x+a.w+13,ay],[a.x+a.w,ay]];
      labelX = ax; labelY = a.y-27;
    } else if (Math.abs(ay - by) < 1 || horizontal && Math.abs(ax - bx) > 1) {
      const sign = Math.sign(bx - ax), start = ax + sign * a.w/2, end = bx - sign * b.w/2;
      const middle = (start + end) / 2;
      points = [[start,ay],[middle,ay],[middle,by],[end,by]];
      labelX = middle; labelY = (ay + by) / 2 - 18;
    } else {
      const sign = Math.sign(by - ay), start = ay + sign*a.h/2, end = by - sign*b.h/2;
      const middle = (start + end) / 2;
      points = [[ax,start],[ax,middle],[bx,middle],[bx,end]];
      labelX = (ax + bx) / 2; labelY = middle - 12;
    }
    const line = (p:number[][], dashed = false) => `<polyline points="${p.map(pair => pair.join(",")).join(" ")}"${dashed ? ' stroke-dasharray="5 4"' : ""}/>`;
    paths.push(line(points,edge.dashed));
    if (edge.arrow) {
      const [x,y] = points.at(-1)!;
      const previous = points.findLast(([px,py]) => px !== x || py !== y);
      if (previous) {
        const ux = Math.sign(x-previous[0]), uy = Math.sign(y-previous[1]);
        paths.push(line([[x-ux*7-uy*4,y-uy*7+ux*4],[x,y],[x-ux*7+uy*4,y-uy*7-ux*4]]));
      }
    }
    if (edge.label) {
      const w = Math.min(160, edge.label.length * 8 + 12);
      marks.push({label:edge.label,x:Math.max(0,Math.min(panel.width-w,labelX-w/2)),y:labelY,w,h:18});
    }
  });
  const {width,height} = panel;
  const src = (stroke:string) => "data:image/svg+xml," + encodeURIComponent(`<svg xmlns="http://www.w3.org/2000/svg" width="${width}" height="${height}" viewBox="0 0 ${width} ${height}"><g stroke="${stroke}" stroke-width="1.4" stroke-linejoin="round" stroke-linecap="round" fill="none">${paths.join("")}</g></svg>`);
  return {src,width,height,marks};
}

export function MermaidPreview(props:{code:string; zh:boolean; scale:number; fallback:() => import("nsh").JSX.Element}) {
  const diagram = parseMermaid(props.code);
  if (!diagram) return props.fallback();
  const layout = drawing(diagram), n = (points:number) => points * props.scale;
  return <Scroll horizontal accessibilityLabel={props.zh ? "Mermaid 图表" : "Mermaid diagram"}
    style={{width:"100%",height:n(layout.height) + 12,backgroundColor:palette.codeBlock,borderRadius:radius.control}}>
    <View style={{flexDirection:"column",height:n(layout.height),width:n(layout.width)}}>
      <Image src={layout.src(palette.secondary)} fadeDuration={0} accessibilityElementsHidden
        style={{position:"absolute",top:0,left:0,width:"100%",height:"100%"}}/>
      <Each of={layout.marks}>{mark => <View style={{position:"absolute",top:n(mark().y),left:n(mark().x),
        width:n(mark().w),height:n(mark().h),backgroundColor:mark().shape ? palette.canvas : palette.codeBlock,
        borderColor:mark().shape === "decision" ? palette.link : palette.line,
        borderWidth:mark().shape && mark().shape !== "endpoint" ? 1 : 0,
        borderRadius:mark().shape === "round" ? n(18) : radius.control,
        justifyContent:"center",alignItems:"center",paddingHorizontal:n(space.xs)}}>
        <Text style={{color:palette.fg,textAlign:"center",fontSize:n(mark().shape ? 13 : 12),
          numberOfLines:mark().shape ? 2 : 1}}>{mark().label}</Text>
      </View>}</Each>
    </View>
  </Scroll>;
}
