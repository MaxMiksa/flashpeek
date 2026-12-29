import { Text, View, mount, signal } from "nsh";
import { currentWindow } from "nsh/desktop";
import { Buffer } from "buffer";
import { randomUUID } from "crypto";
import { mkdir, readFile, rename, rmdir, unlink, writeFile } from "fs/promises";
import { homedir } from "os";
import { join } from "path";
import { PdfPreview } from "../../ui/PdfPreview";
import type { PdfViewPosition } from "../../ui/pdf-reading-position";
import { ChromeTextButton } from "../../ui/PreviewChrome";
import { unscaledVisual } from "../../preview-zoom";
import { notifyRequestChange, optionalStat } from "../../request-files";

mount(() => {
  const root = join(homedir(),"FlashPeek","pdf-resize-tests",randomUUID()), dir = join(root,"request");
  const request = join(dir,"request.previewreq"), command = join(dir,"pdf-page.json"), result = join(dir,"pdf-page-result.json");
  const image = (page:number) => "image-" + String(page).repeat(64) + ".png";
  const png = Buffer.from("iVBORw0KGgoAAAANSUhEUgAAAAYAAAAICAIAAABVpBlvAAAAEUlEQVR4nGNQSFiAhhgGgxAA8Xk2ASsdAZIAAAAASUVORK5CYII=","base64");
  type File = {first:number; count:number; position?:PdfViewPosition};
  const file = signal<File | undefined>(undefined), status = signal("");
  let read:(() => PdfViewPosition) | undefined;
  async function start() {
    await mkdir(dir,{recursive:true});
    await Promise.all([1,2].map(n => writeFile(join(root,image(n)),png)));
    file.set({first:4,count:4,position:{page:4,zoom:2,pan:{x:12,y:-19}}});
  }
  async function render() {
    // The staged first surface may exist before its native load event posts the page request.
    for (let n = 0; n < 100 && !await optionalStat(command); n++)
      await new Promise(resolve => setTimeout(resolve,10));
    const {revision,page} = JSON.parse(await readFile(command,"utf8"));
    await unlink(command);
    await writeFile(result + ".tmp",JSON.stringify({revision,status:"ok",page,pageCount:2,image:image(page),
      width:100,height:800,imageWidth:6,imageHeight:8}));
    await rename(result + ".tmp",result);
    notifyRequestChange();
  }
  async function close() {
    file.set(undefined);
    for (const p of [command,result,result + ".tmp",join(root,image(1)),join(root,image(2))]) if (await optionalStat(p)) await unlink(p);
    await rmdir(dir);
    await rmdir(root);
    status.set("Closed");
  }
  void start().catch(e => status.set(String(e)));
  currentWindow().show();
  return <View style={{flex:1,flexDirection:"column"}}>
    <View style={{flexDirection:"row"}}>
      {[1,2].map(count => <ChromeTextButton label={"Reload to " + count} onPress={() =>
        file.set({first:1,count,position:read?.()})}/>)}
      <ChromeTextButton label="Open PDF" onPress={() => file.set({first:3,count:3})}/>
      <ChromeTextButton label="Render" onPress={() => void render().catch(e => status.set(String(e)))}/>
      <ChromeTextButton label="Read position" onPress={() => {
        const p = read!();
        status.set([p.page,p.zoom,p.pan.x,p.pan.y].join(" / "));
      }}/>
      <ChromeTextButton label="Close" onPress={() => void close().catch(e => status.set(String(e)))}/>
    </View>
    <Text>{status()}</Text>
    {() => {
      const f = file();
      return f ? <PdfPreview request={request} count={f.count} initialPosition={f.position} onPosition={r => { read = r; }}
        first={{page:f.first,image:image(1),width:f.first === 1 ? 100 : 800,height:800}}
        zh={false} textAvailable={false} textByPage={false} scale={1} visualZoom={unscaledVisual}
        onReady={() => {}} onError={() => status.set("Decode failed")} onActionFocus={() => {}} onFeedback={() => {}}/> : null;
    }}
  </View>;
});
