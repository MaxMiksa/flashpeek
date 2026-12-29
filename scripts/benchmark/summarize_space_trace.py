"""Reduce QPC markers to milliseconds. Async work overlaps the opening path."""
import csv
from collections import defaultdict
import json
from pathlib import Path
from statistics import median
import sys
from prepare_space_trace import LAB

KINDS = "未识别 文本 图片 提示 Markdown PDF 视频 音频 文件夹 归档 Office SQLite Notebook Graphviz 表格".split()
STAGES = "①按下响应 ②取选中项 ③识别 ④读取解析 ⑤窗口准备及显示 ⑥排版渲染 ⑦提交后等非空帧 ⑧异步任务".split()


def extract(r):
    if not (r.get("done") and r.get("focused") and r.get("titleOK") and r.get("warm")
            and r.get("captureMethod") == "dxgi-duplication"):
        return None
    scale = 1000 / r["qpcFreqHz"]
    def d(a,b):
        return (r[b]-r[a])*scale
    read = d("read","readEnd")
    nested = r["blitUs"]/1000
    ready = d("trigger","blit")
    # A nonblank sample before our final blit may still be Explorer or a partial frame.
    frame = r.get("firstNonBlankPresentQpc")
    valid = frame and frame >= r["blit"]
    screen = d("trigger","firstNonBlankPresentQpc") if valid else None
    asynchronous = r["asyncType"] and r["asyncEnd"]
    stages = [
        d("trigger","selection"), d("selection","selected"), d("selected","inspected")-read,
        read + d("prep","prepared") + d("decode","sized"),
        d("inspected","prep")+d("prepared","decode")+d("sized","layout")+d("commit","shown")-nested,
        d("layout","commit")+d("shown","blit")+nested,
        screen-ready if valid else None,
        d("asyncStart","asyncEnd") if asynchronous else None
    ]
    assert abs(sum(stages[:6])-ready) < .0001
    return dict(zip(STAGES,stages)) | {
        "按下至提交":ready, "按下至非空帧":d("trigger","firstNonBlankPresentQpc") if valid else None,
        "按下至松键":d("trigger","release"),"按下到钩子":d("trigger","down"),
        "布局":d("layout","paint"),"绘制及贴图":stages[5]-d("layout","paint"),
        "窗口显示调用":d("commit","shown")-nested,"文本读取":read,
        "提交后焦点等":d("blit","done"),
        "按下至异步回调结束":d("trigger","asyncEnd") if asynchronous else None,
        "非空帧后异步余量":max(0,d("firstNonBlankPresentQpc","asyncEnd")) if asynchronous and valid else None,
    }


def summarize(paths):
    groups = defaultdict(list)
    for path in paths:
        for line in path.read_text(encoding="utf8").splitlines():
            row = json.loads(line)
            metrics = extract(row)
            if metrics:
                groups[row["name"]].append((row,metrics))
            else:
                print("excluded",row["name"],row["round"])
    output=[]
    for name,rows in sorted(groups.items()):
        raw,m = rows[0]
        kind=KINDS[raw["kind"]]
        if Path(name).suffix in (".ttf",".otf",".dng") and raw["asyncType"]:
            kind="RAW任务" if name.endswith(".dng") else "字体任务"
        values = {}
        for key in m:
            samples=[a[key] for _,a in rows if a[key] is not None]
            values[key]=round(median(samples),3) if samples else None
        output.append({"样本":name,"类型":kind,"字节":raw["size"],"次数":len(rows),
            "有效非空帧":sum(a["按下至非空帧"] is not None for _,a in rows),
            "内部最大阶段":max(STAGES[:6],key=values.get),**values})
    with (LAB/(paths[0].stem+"-stages.csv")).open("w",encoding="utf-8-sig",newline="") as f:
        writer=csv.DictWriter(f,fieldnames=output[0].keys())
        writer.writeheader()
        writer.writerows(output)
    print(len(output),"files",sum(x["次数"] for x in output),"trials",sum(x["有效非空帧"] for x in output),"frames")


if __name__=="__main__":
    summarize([LAB / (name+".jsonl") for name in sys.argv[1:]])
