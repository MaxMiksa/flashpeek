import { host, mount, signal, Text, View } from "nsh";
import { currentWindow } from "nsh/desktop";
import { Button } from "nsh/base";
import { MarkdownPreview } from "../MarkdownPreview";

const headers = ["编号", "功能", "负责人", "验收说明", "优先级", "阶段", "复测人", "状态"];
const features = ["打开预览", "切换主题", "键盘操作", "图片缩放", "文档定位", "查找内容", "批量浏览", "外部修改", "重新载入", "复制文本", "窗口恢复", "关闭预览"];
const statuses = ["已通过", "待复测", "进行中"];
const longDescription = "在资源管理器中依次打开多份文档，切换预览窗口后检查原来的滚动位置是否保留。回到最后一份文档时，从头读到页尾，确认状态栏不会遮挡正文，关闭窗口后再打开同一文件，仍能看到完整内容。验收说明到此结束。";
const prose = "用键盘继续浏览并逐段核对中文说明，确认每一项操作都有完整记录。";

function table(rows: string[][], labels = headers) {
  return [labels, labels.map(() => "---"), ...rows].map(cells => `| ${cells.join(" | ")} |`).join("\n");
}

function naturalRows() {
  return features.map((feature, index) => [
    `任务${String(index + 1).padStart(2, "0")}`, feature, "小林",
    index === 0 ? "打开正常。" : index === 11 ? longDescription : index % 4 === 0 ? prose : "结果符合预期。",
    index % 2 ? "普通" : "高", "验收", "小陈", index === 11 ? "末行已验收" : statuses[index % statuses.length],
  ]);
}

mount(() => {
  const { scenario, width, height } = host.params;
  const openingSize = { width: Number(width ?? 1200), height: Number(height ?? 1500) };
  currentWindow().setBounds({size:openingSize});
  currentWindow().show();
  if (scenario === "typography" || scenario === "typography-tall") {
    const rows = [
      ["内存占用", "OK", "低"],
      ["流畅度和原生感", "WIDE MAX NOW", "通过"],
      ["中文输入体验", "IME", "正常"],
    ];
    // Repeating only the final row changes the renderer, not the column maxima.
    const data = scenario === "typography" ? rows : [...rows, ...Array(60).fill(rows[2])];
    return <MarkdownPreview request="test.previewreq" body={table(data, ["维度", "Windows", "状态"])}
      styles={{}} zh scale={1} headerInset={0} openingSize={openingSize} onReady={() => {}} onActionFocus={() => {}}/>;
  }
  if (scenario === "breaks") {
    const body = "Prose<br>literal\n\n| Header | A<br/>B |\n|---|---|\n" +
      "| **Bold<br>line** | Escaped \\<br> and &lt;br&gt; |\n| `code<br>` | <br onclick='x'> |";
    return <MarkdownPreview request="test.previewreq" body={body} styles={{}} zh scale={1} headerInset={0}
      openingSize={openingSize} onReady={() => {}} onActionFocus={() => {}}/>;
  }
  if (scenario === "wide" || scenario === "wide64") {
    const cols = scenario === "wide" ? 8 : 64;
    const line = (v:string[]) => "|" + v.join("|") + "|";
    const labels = Array.from({length:cols},(_,i) => i ? (cols === 64 && i < 63 ? String(i+1) : `Column ${i+1}`) : "维度");
    const values = Array.from({length:cols},(_,i) => i ? (cols === 64 ? "Y" :
      i === 1 ? "Long cell with several words" : "long cell with several words") : "内存");
    return <MarkdownPreview request="test.previewreq" body={[line(labels),line(labels.map(() => "---")),line(values)].join("\n")}
      styles={{}} zh scale={1} headerInset={0} openingSize={openingSize} onReady={() => {}} onActionFocus={() => {}}/>;
  }
  if (scenario === "zoom" || scenario === "zoom-tall") {
    const scale = signal(1);
    const body = scenario === "zoom-tall" ? "| Header | Value |\n|---|---|\n" +
      Array.from({length:60}, (_,i) => `| Row${i} | **Rich${i}** |`).join("\n") :
      "Prose\n\n| Header | Value |\n|---|---|\n| Row0 | Top<BR />Bottom |\n\nSee note[^1].\n\n[^1]: Footnote";
    return <View style={{flex:1}}><Button onPress={() => scale.set(1.5)}><Text>Larger</Text></Button>
      <Button onPress={() => scale.set(0.8)}><Text>Smaller</Text></Button>
      <MarkdownPreview request="test.previewreq" body={body} styles={{}} zh scale={scale()}
        headerInset={0} openingSize={openingSize} onReady={() => {}} onActionFocus={() => {}}/></View>;
  }
  if (scenario === "links") {
    const last = signal("");
    const rows = naturalRows();
    rows[0][3] = "[表内附件](docs/note.md)";
    return <View style={{flex:1}}><Text>{last()}</Text><MarkdownPreview request="test.previewreq"
      body={"[正文附件](docs/report.md)\n\n" + table(rows)} styles={{}} zh scale={1}
      headerInset={0} openingSize={openingSize} onReady={() => {}} onActionFocus={() => {}} onFileLink={last.set}/></View>;
  }
  const rows = scenario === "capped" ? Array.from({ length: 3 }, (_, index) => [
    `长文${index + 1}`, "核对说明", "小林", prose.repeat(48), "高", "验收", "小陈", "待复测",
  ]) : scenario === "tall" ? Array.from({ length: 64 }, (_, index) => [
    `虚拟记录${String(index + 1).padStart(2, "0")}`, "浏览行", "小林", "核对当前记录。", "普通", "验收", "小陈", "已通过",
  ]) : naturalRows();

  return <MarkdownPreview request="test.previewreq" body={table(rows)} styles={{}} zh scale={1}
    headerInset={0} openingSize={openingSize} onReady={() => {}} onActionFocus={() => {}}/>;
});
