import { mount, signal, Text, View } from "nsh";
import { currentWindow } from "nsh/desktop";
import { ChromeButton } from "../ui/PreviewChrome";
import { MarkdownOutline } from "../ui/MarkdownOutline";
import { palette } from "../ui/preview-theme";

const entries = [
  {section:1,label:"Personality",level:2},
  {section:3,label:"Writing style",level:3},
  {section:5,label:"Technical communication",level:3},
  {section:8,label:"Writing PR descriptions",level:5},
  {section:13,label:"Using skills",level:2},
  {section:21,label:"How to use skills",level:3},
];

mount(() => {
  const open = signal(true), jump = signal(0);
  currentWindow().show();
  return <View style={{flex:1,flexDirection:"row",backgroundColor:palette.canvas}}>
    <MarkdownOutline entries={entries} open={open()} width={open() ? 216 : 0} top={0} zh={false}
      onJump={jump.set} onActionFocus={() => {}}/>
    <View style={{flex:1}}>
      <ChromeButton icon="outline" label="Toggle outline" onPress={() => open.update(value => !value)}/>
      <Text style={{color:palette.fg}}>{`Document: ${jump()}`}</Text>
    </View>
  </View>;
});
