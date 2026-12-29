import { mount, Text, View } from "nsh";
import { currentWindow } from "nsh/desktop";
import { Editor, TextView } from "nsh/base";
import { ChromeButton } from "../ui/PreviewChrome";
import { markdownStyles, palette } from "../ui/preview-colors";

mount(() => {
  currentWindow().show();
  return <View testID="preview-canvas" style={{flex:1,padding:8,flexDirection:"column",backgroundColor:palette.canvas}}>
    <Text style={{color:palette.fg}}>Preview theme</Text>
    <ChromeButton label="Selected control" icon="pin" selected onPress={() => {}}/>
    <ChromeButton label="Floating control" icon="fit" scrim onPress={() => {}}/>
    <TextView markdown="[A Markdown link](https://example.com)" styles={markdownStyles()}/>
    <Editor accessibilityLabel="Preview editor" defaultValue="Draft" style={{flex:1,backgroundColor:palette.canvas}}
      highlighting={false} lineNumbers={false}/>
  </View>;
});
