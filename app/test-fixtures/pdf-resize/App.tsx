import { Text, View, mount, signal } from "nsh";
import { currentWindow } from "nsh/desktop";
import { Buffer } from "buffer";
import { randomUUID } from "crypto";
import { mkdir, unlink, writeFile } from "fs/promises";
import { homedir } from "os";
import { join } from "path";
import { PdfPreview } from "../../ui/PdfPreview";
import { ChromeTextButton } from "../../ui/PreviewChrome";
import { unscaledVisual } from "../../preview-zoom";

mount(() => {
  const file = signal(0), ready = signal(0), error = signal("");
  const requests = join(homedir(),"FlashPeek","pdf-resize-tests");
  const image = `pdf-resize-test-${randomUUID()}.png`, path = join(requests,image);
  // Opaque blue, 6 × 8, to distinguish the page from the canvas on Windows.
  const png = Buffer.from("iVBORw0KGgoAAAANSUhEUgAAAAYAAAAICAIAAABVpBlvAAAAEUlEQVR4nGNQSFiAhhgGgxAA8Xk2ASsdAZIAAAAASUVORK5CYII=","base64");
  void mkdir(requests,{recursive:true}).then(() => writeFile(path,png)).then(() => file.set(1))
    .catch(e => error.set(String(e)));
  currentWindow().show();
  return <View style={{flex:1,flexDirection:"column"}}>
    <ChromeTextButton label="Switch PDF" onPress={() => file.set(2)}/>
    <ChromeTextButton label="Close PDF" onPress={() => {
      file.set(0);
      void unlink(path).then(() => ready.set(0)).catch(e => error.set(String(e)));
    }}/>
    <Text>{error() || "Ready " + ready()}</Text>
    {() => {
      const page = file();
      return page ? <PdfPreview request={join(requests,`test-${page}`,"preview.previewreq")}
        first={{page,image,width:600,height:800}} count={page} zh={false}
        textAvailable={false} textByPage={false} scale={1} visualZoom={unscaledVisual}
        onReady={() => ready.set(page)} onError={() => error.set("Fixture image failed to load")}
        onActionFocus={() => {}} onFeedback={() => {}}/> : null;
    }}
  </View>;
});
