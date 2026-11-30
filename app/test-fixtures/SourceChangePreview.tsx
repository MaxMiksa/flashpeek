import { Text, View, batch, mount, signal } from "nsh";
import { sourceRefreshAction, type SourceChange } from "../source-refresh";
import { ChromeTextButton } from "../ui/PreviewChrome";
import { SourceChangeNotice } from "../ui/SourceChangeNotice";
import { palette } from "../ui/preview-colors";

function Fixture() {
  const saved = signal("Original preview"), value = signal(saved());
  const change = signal<SourceChange | undefined>(undefined), kept = signal(false);
  let disk:string | undefined = saved(), revision = 0;
  const draft = () => value() !== saved();
  const conflict = () => Boolean(change()) && draft();
  function reload() {
    if (disk === undefined) return;
    batch(() => { saved.set(disk!); value.set(disk!); change.set(undefined); kept.set(false); });
  }
  function update(next:string | undefined) {
    disk = next;
    const event:SourceChange = {revision:++revision,status:next === undefined ? "unavailable" : "changed"};
    if (sourceRefreshAction(event,{value:value(),saved:saved(),status:"dirty"},0) === "reload") reload();
    else change.set(event);
  }
  return <View style={{flex:1,flexDirection:"column"}}>
    <ChromeTextButton label="Type draft" onPress={() => value.set("My unsaved draft")}/>
    <ChromeTextButton label="Modify externally" onPress={() => update("Updated disk preview")}/>
    <ChromeTextButton label="Remove original" onPress={() => update(undefined)}/>
    <ChromeTextButton label="Restore original" onPress={() => update("Restored disk preview")}/>
    <Text style={{color:palette.fg}}>{value()}</Text>
    <If when={change()}>{event => <SourceChangeNotice zh={false} draft={conflict()} kept={kept()}
      unavailable={event().status === "unavailable"} onKeep={() => kept.set(true)} onReload={reload}
      onCopy={() => {}} onActionFocus={() => {}}/>}</If>
  </View>;
}

mount(Fixture);
