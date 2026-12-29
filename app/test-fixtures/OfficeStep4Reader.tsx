import { host, mount } from "nsh";
import { MarkdownPreview } from "../MarkdownPreview";

// Deliberately no active mailbox. A failed page turn must keep the outline
// usable and let the user return to the independently owned first snapshot.
mount(() => {
  const kind = host.params.kind === "xlsx" ? "xlsx" : host.params.kind === "docx" ? "docx" : "pptx";
  const body = kind === "xlsx" ? "2 sheets\n\n## Alpha\n\n| Row | A |\n| --- | --- |\n| 1 | First cell |" : "Safe first section";
  return <MarkdownPreview request="missing/request.previewreq" body={body} styles={{}}
    office officeParts={{kind,names:["Alpha","Beta"],count:2,more:true}} zh={false} scale={1}
    openingSize={{width:720,height:440}} onReady={() => {}} onActionFocus={() => {}}/>;
});
