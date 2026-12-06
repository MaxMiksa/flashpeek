import { host, mount, signal, Text, View } from "nsh";
import { currentWindow } from "nsh/desktop";
import { MarkdownPreview, prepareMarkdownOpening } from "../MarkdownPreview";
import { buildMarkdownOutline } from "../markdown-outline-tree";
import { ChromeButton, PreviewChrome, type OutlineAction } from "../ui/PreviewChrome";
import { MarkdownOutline } from "../ui/MarkdownOutline";
import { palette } from "../ui/preview-colors";
import { chrome } from "../ui/preview-theme";

const tree = buildMarkdownOutline([
  {section:1,label:"Personality",level:2},
  {section:3,label:"Writing style",level:3},
  {section:5,label:"Technical communication",level:3},
  {section:8,label:"Writing PR descriptions",level:5},
  {section:13,label:"Using skills",level:2},
  {section:21,label:"How to use skills",level:3},
]);

mount(() => {
  currentWindow().show();
  if (host.params.fixedOpening) {
    const prose = "A passage long enough to wrap at the opening width. ".repeat(3);
    const body = "# Introduction\n\n[Read more][docs] and a footnote[^one].\n\n" + (prose + "\n\n").repeat(40) +
      "~~~md\n# Not a heading\n~~~\n\n" +
      Array.from({length:6},(_,index) => "### " + (index === 5 ? "A late heading with a deliberately wide label" : `Topic ${index}`) +
        "\n\n" + prose + "\n\n").join("") + "[docs]: next.md\n[^one]: Opening note.\n";
    const openingSize = {width:650,height:380};
    const opening = prepareMarkdownOpening(body,openingSize);
    const reported = signal("");
    const clicked = signal("");
    let hydrate = () => {};
    const firstFrame = new Promise<void>(resolve => { hydrate = resolve; });
    const outline = signal<OutlineAction | null>(null);
    return <View style={{flex:1}}>
      <Text>{reported()}</Text>
      <Text>{clicked()}</Text>
      <ChromeButton icon="outline" label="Finish opening" onPress={() => hydrate()}/>
      <MarkdownPreview request="test.previewreq" body={body} styles={{}} zh={false} scale={1}
        headerInset={0} openingSize={openingSize} takeOpening={() => opening} onOutline={outline.set}
        onFileLink={clicked.set} onReady={() => {
          reported.set(`First paint: ${opening.width}, ${outline() ? "populated" : "pending"}`);
          return firstFrame;
        }}
        onActionFocus={() => {}}/>
    </View>;
  }
  const lateCode = Boolean(host.params.lateCode);
  if (host.params.scrollSpy || lateCode) {
    const railWidth = signal(0);
    const code = lateCode ? "~~~ts\n" + "// Generated ASCII header\n".repeat(1536) + "x".repeat(2049) +
      "\n# Not an outline entry\nconst message = '代码😀';\n~~~\n\n" : "";
    const body = Array.from({length:host.params.compactSpy ? 6 : 20},(_,index) =>
      `${index ? "###" : "#"} ${lateCode && index === 3 ? "中文标题" : index ? `Section ${index}` : "Beginning: a chapter with a deliberately very long heading"}\n\n` +
      Array.from({length:host.params.shortSpy || lateCode ? 1 : 6},(_,paragraph) => `Passage ${index}.${paragraph}. A short line of body text.\n\n`).join("") +
      (index === 2 ? code : "")).join("");
    const inChrome = Boolean(host.params.chromeOutline);
    const action = signal<OutlineAction | null>(null);
    const noop = () => {};
    const reader = () => <MarkdownPreview request="test.previewreq" body={body} styles={{}} zh={false} scale={1}
      headerInset={inChrome ? 0 : chrome.height} onOutline={inChrome ? action.set : undefined}
      railWidth={railWidth()} onSidebar={railWidth.set} openingSize={{width:650,height:380}}
      onReady={noop} onActionFocus={noop}/>;
    return inChrome ? <View style={{flex:1}}>
      <View testID="preview-chrome" style={{height:chrome.height,flexShrink:0}}>
        <PreviewChrome name="Outline.md" size="2 KB" zh={false} image={false} openable={false} locatable={false}
          visible autoHide={false} switchable={false} source={false} pinned={false} update="" outline={action()}
          onActionFocus={noop} onToggleAutoHide={noop} onFileAction={noop} onToggleSource={noop}
          onClose={noop} onPin={noop} onLocate={noop} onUpdate={noop}/>
      </View>
      {reader()}
    </View> : reader();
  }
  const open = signal(true), jump = signal(0);
  return <View style={{flex:1,flexDirection:"row",backgroundColor:palette.canvas}}>
    <MarkdownOutline tree={tree} open={open()} width={open() ? 216 : 0} top={0} zh={false}
      onJump={jump.set} onActionFocus={() => {}}/>
    <View style={{flex:1}}>
      <ChromeButton icon="outline" label="Toggle outline" onPress={() => open.update(value => !value)}/>
      <Text style={{color:palette.fg}}>{`Document: ${jump()}`}</Text>
    </View>
  </View>;
});
