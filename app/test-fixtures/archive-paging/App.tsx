import { View, Text, mount, signal } from "nsh";
import { randomUUID } from "crypto";
import { mkdir, readFile, rmdir, unlink, writeFile } from "fs/promises";
import { homedir } from "os";
import { join } from "path";
import { notifyRequestChange, optionalStat } from "../../request-files";
import { activateSessionParts } from "../../session-parts";
import type { Overview } from "../../preview-content";
import { unscaledVisual } from "../../preview-zoom";
import { ChromeTextButton } from "../../ui/PreviewChrome";
import { OverviewPreview } from "../../ui/OverviewPreview";

const rows = (start:number,count:number) => Array.from({length:count}, (_,i) => ({
  name:"member-" + (start + i) + ".txt", directory:false, encrypted:false, size:0, packed:0, modified:0,
}));
const overview: Overview = {kind:"zip",files:1002,folders:0,total:1002,bytes:0,packedBytes:0,compression:null,
  truncated:false,timedOut:false,listLimited:true,skipped:0,entries:rows(0,500)};
const noop = () => {};
const search = {query:() => "", report:noop, register:noop};
const pause = (ms:number) => new Promise(resolve => setTimeout(resolve,ms));

function Fixture() {
  const session = randomUUID(), root = join(homedir(),"FlashPeek","archive-paging-tests"), dir = join(root,session);
  const request = join(dir,"request.previewreq");
  const command = join(dir,"part-archive-page.json"), reply = join(dir,"part-archive-page-result.json");
  const visible = signal(false), message = signal("Preparing fixture");
  void mkdir(dir,{recursive:true}).then(() => {
    activateSessionParts(request,{version:1,session,generation:1,kind:"archive"});
    visible.set(true);
    message.set("Broker ready");
  }).catch(e => message.set(String(e)));
  async function respond(fail:boolean) {
    let raw = await optionalStat(command);
    for (let n = 0; !raw && n < 40; ++n) { await pause(10); raw = await optionalStat(command); }
    if (!raw) { message.set("No pending request"); return; }
    const part = JSON.parse(await readFile(command,"utf8"));
    if (part.index !== 2 && part.index !== 3) { message.set("Unexpected page"); return; }
    await unlink(command);
    const entries = part.index === 2 ? rows(500,500) : rows(1000,2);
    await writeFile(reply,JSON.stringify({...part,status:fail ? "failed" : "ok",value:{entries,more:part.index === 2}}));
    message.set("Page " + part.index + " · " + part.revision);
    notifyRequestChange();
  }
  async function done() {
    visible.set(false);
    activateSessionParts();
    for (let n = 0; n < 20; ++n) {
      try {
        for (const file of [command,reply]) if (await optionalStat(file)) await unlink(file);
        await rmdir(dir);
        await rmdir(root).catch(() => {}); // Another run may still own a UUID.
        message.set("Fixture cleaned");
        return;
      } catch (e) { if (n === 19) message.set(String(e)); else await pause(20); }
    }
  }
  return <View style={{flex:1,flexDirection:"column"}}>
    <View style={{flexDirection:"row"}}>
      <ChromeTextButton label="Reply" onPress={() => void respond(false)}/>
      <ChromeTextButton label="Fail page" onPress={() => void respond(true)}/>
      <ChromeTextButton label="Clean fixture" onPress={() => void done()}/>
      <Text>{message()}</Text>
    </View>
    <If when={visible()}>
      <OverviewPreview headerInset={0} railWidth={0} onSidebar={noop} onEntry={() => undefined}
        overview={overview} zh={false} request={request} archivePages search={search} searchOpen={false}
        sort={null} onSort={noop} scale={0.5} visualZoom={unscaledVisual} openingSize={{width:600,height:320}}
        onSpace={noop} onActionFocus={noop} onFeedback={noop} onZoomChange={noop}/>
    </If>
  </View>;
}

mount(Fixture);
