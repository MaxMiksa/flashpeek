import { mount, signal, Text, View } from "nsh";
import { currentWindow } from "nsh/desktop";
import type { Direction } from "../preview-interaction";
import { ChromeTextButton, PreviewChrome } from "../ui/PreviewChrome";
import { palette } from "../ui/preview-colors";

mount(() => {
  currentWindow().show();
  const multi = signal(true), direction = signal<Direction | null>(null);
  const noop = () => {};
  return <View style={{flex:1,backgroundColor:palette.canvas}}>
    <PreviewChrome name="project-notes.md" size="12 KiB" zh={false} image={false} openable={false} locatable
      visible autoHide={false} switchable source={false} pinned={false} update=""
      explorerSelection={multi() ? {position:2,count:3} : undefined} onNavigate={direction.set}
      onActionFocus={noop} onToggleAutoHide={noop} onFileAction={noop} onToggleSource={noop}
      onClose={noop} onPin={noop} onLocate={noop} onUpdate={noop}/>
    <View style={{marginTop:60,alignItems:"flex-start"}}>
      <ChromeTextButton label="Single file" onPress={() => multi.set(false)}/>
      <Text style={{color:palette.fg}}>{direction() ?? "No navigation"}</Text>
    </View>
  </View>;
});
