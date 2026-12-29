import { host, mount } from "nsh";
import { parseNotebook } from "../notebook-preview";
import { noticeReason } from "../preview-notice";
import { NotebookPreview } from "../ui/NotebookPreview";
import { PreviewStatus } from "../ui/PreviewChrome";

mount(() => {
  const cells:object[] = [{cell_type:"markdown",source:"# Findings\n\n![no fetch](https://example.invalid/a)"},
    {cell_type:"code",execution_count:7,source:"print(42)",outputs:[
      {output_type:"stream",name:"stdout",text:"42"},
      {output_type:"display_data",data:{"image/png":"iVBORw0KGgoAAAANSUhEUgAAAAQAAAADCAIAAAA7ljmRAAAADElEQVR4nGNgIAoAAAAnAAHKRxGqAAAAAElFTkSuQmCC"}},
      {output_type:"display_data",data:{"text/html":"<script>untrustedOutput()</script>"}}]}];
  if (host.params.partial) cells.push(...Array(199).fill({cell_type:"code",source:""}));
  const r = parseNotebook(host.params.invalid ? "{" : JSON.stringify({nbformat:4,metadata:{language_info:{name:"Python"}},cells}));
  return "content" in r ? <NotebookPreview book={r.content} zh={false} scale={1} headerInset={0}/> :
    <PreviewStatus name="bad.ipynb" size="1 B" reason={noticeReason({kind:"failed",code:r.code},false)}/>;
});
