import { Text, View, mount, signal } from "nsh";
import { randomUUID } from "crypto";
import { mkdir, readFile, rmdir, unlink, writeFile } from "fs/promises";
import { homedir } from "os";
import { join } from "path";
import { notifyRequestChange, optionalStat } from "../../request-files";
import { unscaledVisual } from "../../preview-zoom";
import { OverviewPreview } from "../../ui/OverviewPreview";
import { openChildWindow } from "../../ui/child-window";
import { MarkdownPreview } from "../../MarkdownPreview";

const noop = () => {};
mount(() => {
  const root = join(homedir(),"FlashPeek","child-window-tests"), dir = join(root,randomUUID());
  const request = join(dir,"request.previewreq"), cmd = join(dir,"child-open.json"), reply = join(dir,"child-open-result.json");
  const ready = signal(false), result = signal("");
  const rows = ["z.txt","a.txt","offline","redirect"].map((name,i) => ({
    name,directory:false,cloud:i === 2,link:i === 3,encrypted:false,size:1,packed:0,modified:0,
  }));
  void mkdir(dir,{recursive:true}).then(() => ready.set(true));
  async function click(target:{index:number;name:string} | {href:string}) {
    try {
      const pending = openChildWindow(request,target,() => true);
      for (let i=0; i<100 && !await optionalStat(cmd); ++i) await new Promise(r => setTimeout(r,10));
      const command = JSON.parse(await readFile(cmd,"utf8"));
      await unlink(cmd);
      await writeFile(reply,JSON.stringify({revision:command.revision,status:"opened"}));
      notifyRequestChange();
      await pending;
      result.set(command.href ? "opened " + command.href : command.index + ":" + command.name);
    } catch (e) { result.set(String(e)); }
  }
  async function done() {
    await unlink(reply);
    await rmdir(dir);
    await rmdir(root).catch(() => {});
    result.set("clean");
  }
  return <View style={{flex:1}}>
    <Text>{result()}</Text><Text onPress={() => void done()}>Finish</Text>
    <If when={ready()}>
      <OverviewPreview headerInset={0} railWidth={0} onSidebar={noop} onEntry={() => undefined}
        overview={{kind:"folder",entries:rows,files:4,folders:0,total:4,bytes:4,packedBytes:0,
          compression:null,truncated:false,timedOut:false,listLimited:false,skipped:0}}
        zh={false} request={request} onFolderEntry={(index,name) => void click({index,name})}
        search={{query:() => "",report:noop,register:noop}} searchOpen={false}
        sort={{key:"name",asc:true}} onSort={noop} scale={1} visualZoom={unscaledVisual} openingSize={{width:550,height:350}}
        onSpace={noop} onActionFocus={noop} onFeedback={noop} onZoomChange={noop}/>
      <View style={{height:180}}><MarkdownPreview request={request} body={"[Attachment](a.txt) · [Web](https://example.org/) · [Here](#here)"}
        styles={{}} scale={1} zh={false} openingSize={{width:550,height:180}} headerInset={0} onReady={noop}
        onActionFocus={noop} onFileLink={href => void click({href})}/></View>
    </If>
  </View>;
});
