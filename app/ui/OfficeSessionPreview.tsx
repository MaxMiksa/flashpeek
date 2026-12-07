import { cleanup, effect, Image, keymap, List, signal, Text, View, type ListRef } from "nsh";
import { Button } from "nsh/base";
import { dirname, join } from "path";
import { pathToFileURL } from "url";
import { runnerBudget } from "../load-budget";
import type { OfficeDirectory } from "../office-directory";
import { officePosition, officeReader, sheetIndex, type OfficeFragment, type OfficePage } from "../office-reader";
import { ChromeButton, ChromeTextButton } from "./PreviewChrome";
import { chrome, radius, space, type } from "./preview-theme";
import { palette } from "./preview-colors";

type Props = {
  directory:OfficeDirectory; request:string; first:OfficeFragment; zh:boolean; scale:number;
  railWidth?:number; headerInset?:number; keyboard?:()=>boolean; onSidebar?:(width:number) => void;
  onReady:(plain:boolean) => void; onBody?:(body:string) => void; onActionFocus:(active:boolean) => void;
  onContentReady?:(size:{width:number;height:number}) => void;
  renderBody:(part:OfficeFragment) => import("nsh").JSX.Element;
};

export function OfficeSessionPreview(props:Props) {
  const dir = props.directory, zh = props.zh, slides = dir.kind === "pptx", sheets = dir.kind === "xlsx";
  const rail = (slides || sheets) && dir.count > 1;
  const page = signal<OfficePage>({index:1,content:props.first});
  const reader = officeReader(dir,props.request,props.first,next => {
    page.set(next);
    props.onBody?.(next.content?.body ?? "");
  });
  let outline:ListRef | undefined, ready:number | undefined;
  cleanup(() => {
    reader.close(); cancelAnimationFrame(ready);
    if (rail) props.onSidebar?.(0);
  });
  const n = (size:number) => size * props.scale;
  const position = () => officePosition(dir,page());
  function select(index:number) {
    void reader.select(index);
  }
  function turn(delta:-1|1) {
    if (delta > 0 ? !position().next : !position().previous) return;
    select(page().index + delta);
    if (slides) outline?.scrollToIndex({index:position().group,viewPosition:0.5,animated:false});
  }
  effect(() => slides && dir.count > 1 && props.keyboard?.() ?
    keymap.bind({left:()=>turn(-1),up:()=>turn(-1),right:()=>turn(1),down:()=>turn(1)},{when:"always",overFocused:true}) : undefined);
  let wheel = 0, lastWheel = 0;
  const name = (i:number) => dir.names[i] || (slides ? (zh ? "幻灯片" : "Slide") : (zh ? "工作表" : "Sheet")) + " " + (i + 1);
  const previous = sheets ? (zh ? "上一批行" : "Previous rows") : slides ? (zh ? "上一张幻灯片" : "Previous slide") : (zh ? "上一段" : "Previous section");
  const next = sheets ? (zh ? "下一批行" : "Next rows") : slides ? (zh ? "下一张幻灯片" : "Next slide") : (zh ? "下一段" : "Next section");
  return <View style={{flex:1,width:"100%",minHeight:0,flexDirection:"row",paddingTop:props.headerInset ?? chrome.height}}
    onLayout={({bounds}) => {
      if (bounds.size.width > 0 && bounds.size.height > 0) props.onContentReady?.(bounds.size);
      if (ready === undefined && bounds.size.width > 0) ready = requestAnimationFrame(() => {
        props.onReady(false); if (rail) props.onSidebar?.(150);
      });
    }}>
    {rail ? <List ref={ref => { outline = ref; }} each={dir.names} keyExtractor={(_,i) => String(i)} estimatedItemSize={n(40)}
      accessibilityLabel={slides ? (zh ? "幻灯片导航" : "Slide navigation") : (zh ? "工作表" : "Worksheets")}
      style={{width:n(props.railWidth ?? 150),maxWidth:"40%",borderRightWidth:1,borderColor:palette.line}}
      onFocusIn={() => props.onActionFocus(true)} onFocusOut={() => props.onActionFocus(false)}>
      {(_,i) => <Button accessibilityLabel={`${i()+1} · ${name(i())}`} selected={position().group === i()}
        onPress={() => select(sheets ? sheetIndex(i(),0) : i()+1)}
        style={{minHeight:n(40),padding:n(space.sm),justifyContent:"center",borderRadius:radius.control,
          backgroundColor:position().group === i() ? palette.selected : palette.canvas}}
        hoverStyle={{backgroundColor:position().group === i() ? palette.selected : palette.hover}}
        focusVisibleStyle={{outlineWidth:2,outlineStyle:"solid",outlineColor:palette.focus,outlineOffset:-2}}>
        <Text style={{color:palette.fg,fontSize:n(type.chrome),fontWeight:position().group === i() ? "600" : "400",numberOfLines:2}}>{`${i()+1} · ${name(i())}`}</Text>
      </Button>}
    </List> : null}
    <View style={{flex:1,minWidth:0,minHeight:0,flexDirection:"column"}}>
      <View style={{flex:1,minHeight:0,flexDirection:"column"}}
        onWheel={slides ? event => {
          if (event.modifiers.control || !event.delta.y || Math.abs(event.delta.x) > Math.abs(event.delta.y)) return;
          const now = Date.now();
          if (now - lastWheel > 220) wheel = 0;
          lastWheel = now;
          wheel += event.delta.y * (event.deltaMode === "lines" ? 24 : 1);
          if (Math.abs(wheel) >= 24) { turn(wheel > 0 ? 1 : -1); wheel = 0; }
        } : undefined}>
        {() => {
          const {content,failed,index} = page();
          if (!content) return <View style={{flex:1,alignItems:"center",justifyContent:"center",gap:space.sm}}>
            <Text style={{color:palette.fg,fontSize:n(type.body)}}>{failed ? (zh ? "此部分未能加载。" : "This part could not be loaded.") :
              (zh ? "正在加载…" : "Loading…")}</Text>
            {failed ? <ChromeTextButton label={zh ? "重试" : "Retry"} onPress={() => select(index)}/> : null}
          </View>;
          const frame = slides ? content.officeSlides?.[0]?.frame : undefined;
          if (!frame) return props.renderBody(content);
          const asset = join(dirname(dirname(props.request)),frame.asset), broken = signal(false);
          return <>{() => broken() ? props.renderBody(content) :
            <Image src={pathToFileURL(asset).href} accessibilityLabel={name(index - 1)} fadeDuration={0}
              onLoad={() => runnerBudget.account("office",asset,frame.width,frame.height)} onError={() => broken.set(true)}
              style={{flex:1,width:"100%",objectFit:"contain"}}/>}</>;
        }}
      </View>
      <If when={sheets ? position().next || position().previous : dir.count > 1}>
        <View style={{flexDirection:"row",alignItems:"center",justifyContent:"center",gap:space.sm}}
          onFocusIn={() => props.onActionFocus(true)} onFocusOut={() => props.onActionFocus(false)}>
          <ChromeButton icon="previous" label={previous} disabled={!position().previous} onPress={() => turn(-1)}/>
          <Text style={{color:palette.fg,fontSize:n(type.chrome)}}>{sheets ? (zh ? "行组 " : "Row group ") + (position().offset+1) :
            `${page().index} / ${dir.count}`}</Text>
          <ChromeButton icon="next" label={next} disabled={!position().next} onPress={() => turn(1)}/>
        </View>
      </If>
    </View>
  </View>;
}
