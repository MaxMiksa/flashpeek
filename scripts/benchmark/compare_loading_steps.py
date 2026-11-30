"""Compare fixed loading runs; keep the historical Step 3 report reproducible."""
import argparse
from collections import defaultdict
from decimal import Decimal
import json
from pathlib import Path
import shutil
from statistics import median


STEPS = ("step1-baseline", "step2-scheme-a", "step3-scheme-b")
HEADER_KEYS = ("benchmark", "seed", "trials", "os", "cpu", "installed_memory_bytes", "isolated_desktop",
               "fixture_drive", "file_bytes", "wide_top_level_files", "pdf_pages", "production_ready_budget_ms",
               "observation_timeout_s", "hold_s", "burst_gap_s", "warm_reopen_s", "warm_window_s",
               "poll_ms", "python", "pillow", "psutil")
BASELINE = ("title_ms", "preview_internal_ready_ms", "client_pixels_ms", "peak_private_bytes", "peak_working_set_bytes")
FOLDER = "idle-open/folder-wide-6000"
PDF = "pdf-thumbnails/document-24p.pdf"
VIDEO = "idle-open/video-4k.mp4"
RECOVERY = "heavy-light-close/small.txt"
CORE = ((FOLDER, "staged_at_ms"), (FOLDER, "client_pixels_ms"), (FOLDER, "host_private_growth_bytes"),
        (PDF, "peak_private_bytes"), ("pdf/rail", "client_pixels_ms"), ("pdf/next_2", "client_pixels_ms"),
        ("pdf/next_3", "client_pixels_ms"), ("pdf/jump_5", "client_pixels_ms"), ("pdf/next_6", "client_pixels_ms"),
        (VIDEO, "peak_private_bytes"), (VIDEO, "end_private_bytes"), (RECOVERY, "zero_after_hide_ms"))


def metrics(key):
    if key.startswith("pdf/"):
        return BASELINE[2:]
    if key == "recovery/heavy":
        return BASELINE[:3]
    if key.startswith("recovery/"):
        return ("private_bytes", "working_set_bytes")
    extra = {RECOVERY: ("dismiss_title_ms", "dismiss_resources_ms", "zero_after_hide_ms"),
             FOLDER: ("staged_at_ms", "host_private_growth_bytes"),
             VIDEO: ("end_private_bytes", "dismiss_resources_ms"),
             "burst/switch-5.jpg": ("visible_title_ms",)}
    return BASELINE + extra.get(key, ())


def read_run(directory):
    path = directory / "baseline.jsonl"
    records = [json.loads(line, parse_float=Decimal) for line in path.read_text(encoding="utf-8").splitlines()]
    if not records or records[0]["type"] != "run" or records[-1]["type"] != "cleanup":
        raise ValueError(f"Incomplete run: {path}")
    trials = [r for r in records if r["type"] == "trial"]
    order = [(r["trial"], r["lane"] + "/" + r["fixture"]) for r in trials]
    cases = set(k for _, k in order)
    if (records[0]["trials"] != 5 or len(cases) != 10 or len(order) != 50 or
            set(order) != {(i, case) for case in cases for i in range(1, 6)}):
        raise ValueError(f"Expected 10 distinct scenarios x 5 trials: {path}")
    groups = defaultdict(list)
    for (_, case), row in zip(order, trials):
        groups[case].append(row)
        for action in row.get("actions", []):
            groups["pdf/" + action["action"]].append(action)
        if case == RECOVERY:
            for k in ("heavy", "heavy_hold", "light_hold"):
                if k in row:
                    groups["recovery/" + k].append(row[k])
            for k, point in row.get("after_hide", {}).items():
                groups["recovery/after_hide_" + k].append(point)
    return records, order, groups


def samples(group, case, metric):
    return [Decimal(row[metric]) / (1000000 if metric.endswith("bytes") else 1)
            for row in group.get(case, []) if row.get(metric) is not None]


def cell(values):
    return f"{median(values):.1f} / {max(values):.1f} ({len(values)}/5)" if values else "— (0/5)"


def delta(before, after):
    return f"{median(after)-median(before):+.1f}" if before and after else "—"


def compare(base):
    runs = [read_run(base / step) for step in STEPS]
    if not all(runs[2][0][0].get(key) is True for key in ("session_parts_requested", "folder_audit_after_all_timers")):
        raise ValueError("Not a session-parts Step 3 run")
    for i, (records, order, _) in enumerate(runs[1:], 2):
        if order != runs[0][1]:
            raise ValueError(f"Step {i}: case order differs")
        for key in HEADER_KEYS:
            if records[0][key] != runs[0][0][0][key]:
                raise ValueError(f"Step {i}: measurement header differs: {key}")
    groups = [r[2] for r in runs]
    audit = [r for r in runs[2][0] if r["type"] == "folder-audit"]
    complete_audit = (len(audit) == 1 and audit[0].get("verified") is True and audit[0].get("total") == 6000
                      and audit[0].get("pages") == 12 and audit[0].get("exact_sorted_names") is True)
    verified = [sum(r.get("verified") is True for r in run if r["type"] == "trial") for run, _, _ in runs]
    isolated = [r[-1].get("production_trays_unchanged") is True and r[-1].get("test_processes_left") == []
                for r, _, _ in runs]
    lines = ["# 加载架构三步对比", "",
             f"逐轮验证：Step 1 **{verified[0]}/50**，Step 2 **{verified[1]}/50**，Step 3 **{verified[2]}/50**；"
             f"独立会话 6,000 项最终顺序：**{'通过' if complete_audit else '未验证'}**。",
             "", "同一机器、素材、场景顺序及计时/采样预算；均为隔离桌面、热文件缓存。"
             "每列为 **中位数 / 最大值（读数/计划轮数）**，单位 ms 或十进制 MB；Δ 为中位数之差。"
             "保留全部非空读数，不用零代替漏采；每场景只有五轮，不据此推断显著性。",
             "", "[Step 1 原始数据](../step1-baseline/baseline.jsonl) · [Step 2 原始数据](../step2-scheme-a/baseline.jsonl)"
             " · [Step 3 原始数据](baseline.jsonl) · [重算脚本](compare_loading_steps.py)", "",
             "## 核心指标", ""]

    def table(keys, with_case=True):
        lines.extend(["| 指标 | Step 1 基线 | Step 2 方案 A | Step 3 方案 B | Δ 2→3 | Δ 1→3 |",
                      "| --- | ---: | ---: | ---: | ---: | ---: |"])
        for case, m in keys:
            v = [samples(g, case, m) for g in groups]
            label = (case + " · " if with_case else "") + m
            lines.append("| " + " | ".join([label, *(cell(s) for s in v), delta(v[1], v[2]), delta(v[0], v[2])]) + " |")
        lines.append("")

    table(CORE)
    lines += ["宽目录：前两步以首屏分页总数核验；第 3 步首屏验证有界条目和协商标识，全部计时完成后才通过独立"
              "会话请求索引和续页，逐项比对已知的 6,000 个有序文件名。宿主私有增长单列，不加进产品进程树峰值。"
              "PDF 栏仍按相同位置的第 2 页缩略图色块判定，结果信封的补充核验不在 UI 动作计时内。", "",
              "## 4K：观察到什么，不能推出什么", "",
              "测量对象是进程私有提交（不是 GPU 专用显存）。以下三列为**各组进程自身**的私有峰值，不能相加当作整树同时峰值。", "",
              "| 项目（私有 MB） | Step 1 | Step 2 | Step 3 |", "| --- | ---: | ---: | ---: |"]
    # Read both new samples and the pre-rename process keys in historical runs.
    for process in ("flashpeek.exe", "flashpeekmedia.exe", "flashpeek.runner.exe"):
        legacy = process.replace("flashpeek", "preview", 1)
        def peak(row):
            components = row.get("component_peaks_bytes", {})
            return components.get(process, components.get(legacy))
        vals = [[Decimal(p[0])/1000000 for r in g[VIDEO] if (p := peak(r)) is not None] for g in groups]
        lines.append("| " + " | ".join([process, *(cell(s) for s in vals)]) + " |")
    lines += ["", "Step 1/2 的五轮均已并行建窗；Step 2 由启动器另起同名观察器，通知缓冲为 16 KiB。"
              "五轮中该组由最多 1 个变为最多 2 个；Step 2 整组私有峰值也不到 3.3 MB，不能解释整树中位数 +19.3 MB。"
              "4K 解码进程自身的采样峰值中位数没有升高。整树最大值反而从 165.3 降到 157.0 MB；"
              "Step 2 取中位数的那一轮，整树峰值采样周期内至少包含 43.1 MB Runner 和 52.7 MB 解码进程"
              "（整树减去另外两组各自最大可能贡献）。这支持瞬态重叠，不足以还原采样间真实高水位、分配栈或证明纯随机抖动。"
              "没有发现足以指向新增 19 MB 覆盖缓冲或泄漏的证据。"
              "详见 [Step 2 实现与补丁](../step2-scheme-a/implementation.md)。", "",
              "Step 3 直接保留整树私有峰值那一个原采样点的进程组拆分（不增加轮询或 OS 查询）：", "",
              "| 轮 | 整树 MB | 同采样点分解 MB | 缺读 PID |", "| ---: | ---: | --- | --- |"]
    for row in groups[2][VIDEO]:
        point = row.get("private_peak_sample") or {}
        components = point.get("component_private_bytes", {})
        if components and sum(components.values()) != row["peak_private_bytes"]:
            raise ValueError("Inconsistent simultaneous private peak")
        detail = "；".join(f"{k} {v/1e6:.1f}" for k, v in sorted(components.items()))
        total = row.get("peak_private_bytes")
        shown = f"{total / 1e6:.1f}" if total is not None else "—"
        lines.append(f"| {row['trial']} | {shown} | "
                     f"{detail or '未采集'} | {point.get('unreadable_pids','—')} |")
    lines += ["", "## 是否扩面", ""]
    targets = CORE[0], CORE[3], CORE[4]
    turns = [("pdf/" + s, "client_pixels_ms") for s in ("next_2","next_3","jump_5","next_6")]
    if (not complete_audit or verified[2] != 50 or not all(isolated) or
            any(len(samples(g, *t)) != 5 for t in (*targets, *turns) for g in groups[1:])):
        lines.append("暂不建议扩面：计时轮、目录完整性或隔离验证尚未全部通过；先定位未验证项。")
    else:
        lower = sum(median(samples(groups[2], *t)) < median(samples(groups[1], *t)) for t in targets)
        faster = sum(median(samples(groups[2], *t)) < median(samples(groups[1], *t)) for t in turns)
        lines.append(f"目录准备时间、24 页 PDF 整树峰值、缩略栏首批像素三项中，有 {lower}/3 项中位数低于 Step 2；"
                     f"四次正文翻页/跳页有 {faster}/4 项更快。"
                     + ("可推进单一只读格式的受控试点，不支持一次迁移全部格式。" if lower >= 2 and faster >= 2 else
                        "不建议直接扩面；先区分首屏、后台索引和正文渲染的收益及代价，再决定下一项只读试点。"))
    lines += ["当前口径不测跨卷视频可播时间、Office 首张以外的数据准备成本或文本编辑/保存冲突；"
              "目录首屏更早也不等于完整排序更早。后续应为拟迁移格式补同口径场景、草稿/取消/退租门槛再决策。",
              "", "## 逐场景完整读数", ""]
    for case in dict.fromkeys(k for g in groups for k in g):
        lines += [f"### {case}", ""]
        table(((case, m) for m in metrics(case)), False)
    lines += ["## 隔离与未验证项", ""]
    for num, (records, _, _) in enumerate(runs, 1):
        lines.append(f"- Step {num}：桌面托盘身份不变且无隔离进程残留：{isolated[num-1]}；"
                     f"强制清理 {records[-1].get('forced_terminations')} 次。")
        for r in records:
            if r["type"] == "trial" and not r["verified"]:
                lines.append(f"  - 第 {r['trial']} 轮 {r['lane']}/{r['fixture']}：{r.get('verification_issue')}。")
    out = base / STEPS[-1]
    script = out / "compare_loading_steps.py"
    if Path(__file__).resolve() != script.resolve():
        shutil.copyfile(__file__, script)
    path = out / "comparison-3steps.md"
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")
    return path


STEP4 = "step4-scheme-b-full"
SLIDES = "idle-open/slides.pptx"
WARM = "warm-reopen/small.txt"


def compare_four(base):
    steps = (*STEPS, STEP4)
    runs = [read_run(base / step) for step in steps]
    core = ((SLIDES, "staged_at_ms"), (SLIDES, "client_pixels_ms"), (WARM, "client_pixels_ms"), *CORE)
    lines = ["# FlashPeek 加载架构 · 四步横比", "",
             "供产品验收使用。同机同素材，隔离桌面、热文件缓存、固定随机顺序；每步 10 个场景各 5 次。",
             "时间为 ms，内存为十进制 MB。每格为中位数 / 最大值（有效样本数 / 5）；不补零，也不剔除慢样本。", ""]
    for i, (records, order, _) in enumerate(runs, 1):
        if order != runs[0][1] or any(records[0][k] != runs[0][0][0][k] for k in HEADER_KEYS):
            raise ValueError(f"Step {i}: different measurement conditions")
        verified = sum(r.get("verified") is True for r in records if r["type"] == "trial")
        cleanup = records[-1]
        if i >= 3 and not any(r.get("type") == "folder-audit" and r.get("verified") is True and
                               r.get("total") == 6000 and r.get("pages") == 12 and r.get("exact_sorted_names") is True
                               for r in records):
            raise ValueError(f"Step {i}: incomplete independent folder audit")
        lines.append(f"- [Step {i} 原始读数](../{steps[i-1]}/baseline.jsonl)：验证 {verified}/50；"
                     f"强制清理 {cleanup['forced_terminations']} 次，残留进程 {len(cleanup['test_processes_left'])} 个，"
                     f"桌面托盘身份{'未变' if cleanup['production_trays_unchanged'] else '发生变化'}。")
    groups = [g for _, _, g in runs]

    office = next((r for r in runs[-1][0] if r["type"] == "office-ui-audit"), {})
    cleanup = next((r for r in runs[-1][0] if r["type"] == "session-cleanup"), {})
    if (set(office.get("verified", [])) != {"slides.pptx", "workbook.xlsx", "document.docx"} or
            cleanup.get("remaining") != 0 or cleanup.get("checked", 0) < 50):
        raise ValueError("Step 4: incomplete post-timing controls or cleanup audit")
    lines.append(f"- Step 4 计时后在隔离桌面实际操作 PPTX 下一张、XLSX 下一批行和 DOCX 下一段，三条路径均取得"
                 f"第二份内容的对应回执。共复查 {cleanup['checked']} 个本轮请求目录，残留 0。")

    def table(keys):
        lines.extend(["| 指标 | Step 1 基线 | Step 2 方案 A | Step 3 目录/PDF | Step 4 扩面 | Δ 3→4 |",
                      "| --- | ---: | ---: | ---: | ---: | ---: |"])
        for case, metric in keys:
            v = [samples(g, case, metric) for g in groups]
            lines.append("| " + " | ".join([f"{case} · {metric}", *(cell(s) for s in v), delta(v[2], v[3])]) + " |")
        lines.append("")

    lines.extend(["", "## 核心指标", ""])
    table(core)
    lines += ["PPTX 分开看宿主发布与客户区像素：后者含建窗/绘制，非逐像素内容校验。Step 4 在 ready 后核验 12 页清单、"
              "单张首帧与 office 会话。目录在所有计时结束后单独核验 6,000 个最终有序名称。"
              "PDF 与视频峰值仅指进程树私有提交，不代表显存。", "",
              "固定 50 轮中的 4K 视频走同卷，不能用于推算跨卷可播时延。XLSX、DOCX、跨卷复制、编辑和兼容性"
              "由回归测试覆盖，不据这张表宣称加速。每场景仅 5 次，无显著性推断。", "",
              "## 完整读数", ""]
    for case in dict.fromkeys(k for g in groups for k in g):
        lines += [f"### {case}", ""]
        keys = metrics(case) + (("staged_at_ms",) if case == SLIDES else ())
        table((case, metric) for metric in keys)
    out = base / STEP4
    script = out / Path(__file__).name
    if script.resolve() != Path(__file__).resolve():
        shutil.copyfile(__file__, script)
    path = out / "comparison-4steps.md"
    path.write_text("\n".join(lines) + "\n[重算脚本](compare_loading_steps.py)（参数 `--four`）。\n", encoding="utf-8")
    return path


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    here = Path(__file__).resolve().parent
    parser.add_argument("--base", type=Path, default=here.parent if here.name in (STEPS[-1], STEP4) else here)
    parser.add_argument("--four", action="store_true")
    args = parser.parse_args()
    print((compare_four if args.four else compare)(args.base.resolve()))
