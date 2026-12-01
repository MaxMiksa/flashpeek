import { Text, View, cleanup, effect, keymap, signal } from "nsh";
import type { InputRef } from "nsh/types";
import { Input } from "nsh/base";
import { ChromeButton } from "./PreviewChrome";
import { radius, space, type } from "./preview-theme";
import { palette } from "./preview-colors";

export type SearchNavigation = {
  query: () => string;
  report: (count:number, current:number) => void;
  register: (move:((step:1 | -1) => void) | undefined) => void;
};

export const inlineInput = () => ({fontSize:type.chrome,color:palette.fg,backgroundColor:palette.codeBlock,
  borderWidth:1,borderColor:palette.inputEdge,borderRadius:radius.control,height:30,paddingHorizontal:space.sm} as const);

export function SearchBar(props: {zh:boolean; query:string; current:number; count:number;
  autoFocus?: boolean;
  onQuery:(value:string) => void; onMove:(step:1 | -1) => void; onClose:() => void;
  onInputFocus:(focused:boolean) => void;
  onFocusHandle:(focus:(() => void) | undefined) => void}) {
  const focused = signal(false), composing = signal(false);
  const zh = props.zh;
  let frame: number | undefined, input: InputRef | undefined;
  cleanup(() => { cancelAnimationFrame(frame); props.onFocusHandle(undefined); props.onInputFocus(false); });
  effect(() => focused() && !composing() ? keymap.bind({"enter":() => props.onMove(1),
    "shift+enter":() => props.onMove(-1)}, {when:"always",overFocused:true}) : undefined);
  return <View style={{width:"100%",flexShrink:0,flexDirection:"row",alignItems:"center",paddingHorizontal:space.sm,paddingVertical:space.xs,
    gap:space.xs,borderBottomWidth:1,borderColor:palette.line,backgroundColor:palette.canvas}} role="search">
    <Input accessibilityLabel={zh ? "在页面中查找" : "Find in preview"}
      placeholder={zh ? "查找…" : "Find…"} value={props.query} maxLength={256}
      onChange={e => props.onQuery(e.value)} submitBehavior="submit" style={{...inlineInput(),flex:1,minWidth:48}}
      focusStyle={{borderColor:palette.focus}}
      onCompositionChange={event => composing.set(event.composing)}
      onFocus={() => { focused.set(true); props.onInputFocus(true); }}
      onBlur={() => { focused.set(false); props.onInputFocus(false); }}
      ref={ref => {
        input = ref;
        props.onFocusHandle(() => { ref.focus(); ref.setSelection(0, props.query.length); });
        if (props.autoFocus !== false) frame = requestAnimationFrame(() => input?.focus());
      }}/>
    <Text accessibilityLiveRegion="polite" style={{color:palette.fg,fontSize:type.chrome,fontVariant:["tabular-nums"],
      paddingHorizontal:space.xs}}>{props.query ? String(props.current) + " / " + props.count : ""}</Text>
    <ChromeButton label={zh ? "上一个匹配" : "Previous match"} icon="previous" shortcut="Shift+Enter"
      disabled={!props.count} onPress={() => props.onMove(-1)}/>
    <ChromeButton label={zh ? "下一个匹配" : "Next match"} icon="next" shortcut="Enter"
      disabled={!props.count} onPress={() => props.onMove(1)}/>
    <ChromeButton label={zh ? "关闭搜索" : "Close search"} icon="close" shortcut="Esc" onPress={props.onClose}/>
  </View>;
}
