"""Build and run the fixed FlashPeek loading evaluation. Usage: --output-dir NEW_DIR."""
import argparse
from collections import Counter, defaultdict
from contextlib import ExitStack, redirect_stderr, redirect_stdout
import json
import os
from pathlib import Path
import platform
import random
import subprocess
import sys
import tempfile
import time
import traceback

import PIL
import psutil

from loading_desktop import on_private_desktop
from loading_parts_audit import audit_folder, valid_offer
from loading_scenarios import WIDE, PDF, HEAVY, LIGHT, PDF_ACTIONS, audit_office_ui, make_fixtures, pdf_scenario, pixel_probes, recovery_scenario
from run import (HERE, POLL, TRAY, WARM_REOPEN_S, WARM_WINDOW_S, Metadata, FlashPeek, burst, command, measure,
                 median, pipe, private_desktop, processes, set_dpi, warm_reopen, windows_info)


REPO = HERE.parents[1]
NSH = Path(r"D:\Apps\NSH\bin\nsh.exe")
SEED = 60317
TRIALS = 5
CORE = ("small.txt", "log-32m.log", "slides.pptx", "document.pdf", "video-4k.mp4")
SWITCH = tuple(f"switch-{i}.jpg" for i in range(6))
CASES = (*(("idle-open", name) for name in CORE),
         ("idle-open", WIDE), ("pdf-thumbnails", PDF), ("heavy-light-close", LIGHT),
         ("burst", SWITCH[-1]), ("warm-reopen", LIGHT))
OBSERVE = argparse.Namespace(pixels=True, timeout=4.5, hold=.85, gap=.30, pixel_probes=pixel_probes())


def jsonl(out, row):
    out.write(json.dumps(row, ensure_ascii=True) + "\n")
    out.flush()


def installed_trays():
    result = []
    for pid, _, name in processes():
        if name == TRAY:
            try:
                p = psutil.Process(pid)
                if Path(p.exe()).resolve() == Path(r"D:\Apps\FlashPeek\FlashPeekHotkey.exe"):
                    result.append(dict(pid=pid, created=p.create_time()))
            except psutil.Error:
                continue
    return sorted(result, key=lambda item: item["pid"])


def verified(row):
    if "workflow_status" in row:
        return row["workflow_status"] == "verified"
    if row["lane"] in ("pdf-thumbnails", "heavy-light-close"):
        return False
    if row.get("status") not in ("ready", "degraded") or row.get("client_pixels_ms") is None:
        return False
    if row["lane"] == "warm-reopen":
        return bool(row.get("reused_runner")) and not (row.get("content") or {}).get("sessionParts")
    content = row.get("content") or {}
    if row["fixture"] == WIDE:
        overview = content.get("overview") or {}
        return (valid_offer(content.get("sessionParts"), "folder") and overview.get("kind") == "folder" and
                "folderPages" not in content and 0 < overview.get("firstPageRows", 0) <= 32)
    if row["fixture"] == "slides.pptx":
        return (valid_offer(content.get("sessionParts"), "office") and content.get("officeCount") == 12 and
                content.get("officeInitialFrames") == 1 and content.get("bodyFormat") == "office-markdown")
    expectation = {LIGHT: "body", "log-32m.log": "textPaging", "slides.pptx": "officeSlides",
                   "document.pdf": "image", "video-4k.mp4": "media", SWITCH[-1]: "image"}
    return bool(content.get(expectation[row["fixture"]]))


def verification_issue(row):
    if row.get("failure_reason"):
        return row["failure_reason"]
    if row.get("workflow_status") not in (None, "verified"):
        return row["workflow_status"]
    if row.get("client_pixels_ms") is None:
        return "no-verified-client-pixels"
    if row["lane"] == "warm-reopen":
        return "runner-not-reused"
    return "unexpected-content-or-outcome"


def run_cases(out, work, head, product_dirty):
    package = work / "bench" / "isolated" / "FlashPeek"
    root = work / "bench" / "fixtures"
    app_id = json.loads((package / "nsh/app.json").read_text(encoding="utf-8-sig"))["id"]
    files = (*CORE, *SWITCH, HEAVY, PDF)
    for name in files:
        (root / name).read_bytes()
    for entry in sorted((root / WIDE).iterdir()):
        entry.read_bytes()
    rng = random.Random(SEED)
    set_dpi(-4)
    trays = installed_trays()
    with (out / "baseline.jsonl").open("x", encoding="utf-8") as data, private_desktop(package, app_id), ExitStack() as stack:
        # Initialize the UIA client before any timed PDF actions.
        from pywinauto import Desktop
        automation = Desktop(backend="uia")
        initial = list(processes())
        meta = Metadata(stack.enter_context(pipe("pwsh", ["-NoProfile", "-File", HERE / "Observe-ProcessTitle.ps1"])))
        exe = package / "FlashPeek.exe"
        driver = stack.enter_context(pipe(work / "bench" / "FlashPeekBenchmark.exe", [exe, root, "--loading-eval"]))
        app = FlashPeek(exe, driver, initial, meta.proc.pid, whole_tree=True)
        jsonl(data, dict(type="run", benchmark="loading-eval-v1", preview_commit=head, working_tree_build=product_dirty,
                         trials=TRIALS, seed=SEED, session_parts_requested=True, folder_audit_after_all_timers=True,
                         time=time.strftime("%FT%T%z"), os=windows_info(), cpu=os.environ.get("PROCESSOR_IDENTIFIER"),
                         installed_memory_bytes=psutil.virtual_memory().total, isolated_desktop=True, app_id=app_id,
                         fixture_drive=root.drive, production_ready_budget_ms=2200, observation_timeout_s=OBSERVE.timeout,
                         hold_s=OBSERVE.hold, burst_gap_s=OBSERVE.gap, warm_reopen_s=WARM_REOPEN_S,
                         warm_window_s=WARM_WINDOW_S, poll_ms=POLL * 1000,
                         python=platform.python_version(), pillow=PIL.__version__, psutil=psutil.__version__,
                         file_bytes={name: (root / name).stat().st_size for name in files}, wide_top_level_files=6000,
                         pdf_pages=24, production_trays_before=trays))
        try:
            app.start_tray()
            if app.tray.poll() is not None or not app.hotkey.exists():
                raise RuntimeError("Isolated listener did not start")
            # No requests during listener startup. This is the same fixed prewarm
            # used by the historical idle-open lane.
            time.sleep(2.5)
            if app.tray.poll() is not None or command(app.hotkey, ["--status"]).wait(3) != 0:
                raise RuntimeError("Isolated listener did not report ready")
            for trial in range(1, TRIALS + 1):
                order = list(CASES)
                rng.shuffle(order)
                for lane, name in order:
                    before = app.forced
                    try:
                        if lane == "idle-open":
                            row = measure(app, meta, root / name, OBSERVE, lane, trial, None)
                        elif lane == "burst":
                            row = burst(app, meta, [root / n for n in SWITCH], OBSERVE, trial)
                        elif lane == "warm-reopen":
                            row = warm_reopen(app, meta, root / name, OBSERVE, trial)
                        elif lane == "pdf-thumbnails":
                            row = pdf_scenario(app, meta, root, OBSERVE, automation)
                        else:
                            row = recovery_scenario(app, meta, root, OBSERVE)
                    except Exception as exc:
                        traceback.print_exc()
                        row = dict(status="harness-error", failure_stage="harness", failure_reason=str(exc))
                    row.update(type="trial", lane=lane, fixture=name, trial=trial, app="FlashPeek")
                    try:
                        app.reset()
                    finally:
                        passed = verified(row)
                        row.update(verified=passed, verification_issue=None if passed else verification_issue(row),
                                   forced_cleanup=app.forced - before)
                        jsonl(data, row)
                        print(trial, lane, name, row["status"], row["verified"], flush=True)
            # Once ALL timers, including dismiss/recovery, have stopped. The
            # audit uses the exact same fixture and production producer, but a
            # separate session: it never posts into a live view's revision lane.
            jsonl(data, audit_office_ui(app, meta, root, automation))
            try:
                jsonl(data, audit_folder(app, work / "bench"))
            except Exception as exc:
                jsonl(data, dict(type="folder-audit", verified=False, error=str(exc)))
                raise
            cleaned = app.reply(app.issue(action="audit-cleanup"))
            jsonl(data, dict(type="session-cleanup", remaining=cleaned["remaining"], checked=cleaned["checkedRequests"]))
            if cleaned["remaining"] or cleaned["checkedRequests"] < TRIALS * len(CASES):
                raise RuntimeError("Isolated session cleanup audit failed")
        finally:
            try:
                app.stop_tray()
            finally:
                app.reset()
                remaining, _ = app.discover()
                final_trays = installed_trays()
                jsonl(data, dict(type="cleanup", forced_terminations=app.forced,
                                 test_processes_left=[p.pid for p, _ in remaining],
                                 production_trays_after=final_trays, production_trays_unchanged=trays == final_trays))
                if remaining or trays != final_trays or app.forced:
                    raise RuntimeError("Cleanup or production-tray invariant failed; see baseline.jsonl")


def show(value):
    return "—" if value is None else f"{value:.1f}"


def stat(rows, key, divisor=1):
    values = [r[key] for r in rows if r.get(key) is not None]
    return f"{show(median(rows, key, divisor))} / {show(max(values) / divisor if values else None)} ({len(values)}/{len(rows)})"


def mem_pair(rows):
    return " / ".join(show(median(rows, key, 1e6)) for key in ("private_bytes", "working_set_bytes"))


def tests_section(out, head):
    timing, retest = out / "test-timing.json", out / "test-recheck-timing.json"
    if out.name != "step1-baseline" or not head.startswith("54997d8") or not timing.is_file() or not retest.is_file():
        return []
    first = json.loads(timing.read_text(encoding="utf-8-sig"))
    repeat = json.loads(retest.read_text(encoding="utf-8-sig"))
    node_lines = {line.split()[1]: int(line.split()[2]) for line in
                  (out / "test-node.log").read_text(encoding="utf-8-sig").splitlines()
                  if line.startswith(("# tests ", "# pass ", "# fail "))}
    return [
        "## 全量测试（54997d8）", "",
        "| 入口 | 通过 / 失败 / 未执行 | 墙钟耗时 | 日志 |",
        "| --- | ---: | ---: | --- |",
        f"| Test-Preview.ps1 首轮 | 7 / 1 / 1 | {first['preview_s']:.3f} s | [日志](test-preview.log) |",
        f"| Test-Preview.ps1 串行复测 | 9 / 0 / 0 | {repeat['preview_s']:.3f} s | [日志](test-preview-recheck.log) |",
        f"| Node 单测 | {node_lines['pass']} / {node_lines['fail']} / 0 | {first['node_s']:.3f} s | [日志](test-node.log) |",
        "",
        "原生脚本没有逐断言计数；9 个可核对的检查单元为 NSH check、3 个原生测试程序、3 个 CLI 管道检查、RequestTests、UpdaterTests。"
        "首轮 RequestTests 在 `wedged playback probe is killed without publishing media` 断言处失败，UpdaterTests 未执行；"
        "串行全量复测通过。失败断言有 2.3 秒上限；没有证据可区分是超限还是输出/返回值不符。"
        "Node 共 65 项，无跳过或取消。", "",
        "```powershell",
        ".\\scripts\\Test-Preview.ps1 -NshExe 'D:\\Apps\\NSH\\bin\\nsh.exe'",
        "node --test --test-reporter=tap app/*.test.mjs",
        "```", "",
    ]


def report(out):
    data = [json.loads(line) for line in (out / "baseline.jsonl").read_text(encoding="utf-8").splitlines()]
    header = data[0]
    groups = defaultdict(list)
    for row in data:
        if row["type"] == "trial":
            groups[row["lane"], row["fixture"]].append(row)
    cleanup = next((row for row in data if row["type"] == "cleanup"), {})
    followup_dirs = ("step2-comparison", "step3-comparison") if out.name == "step1-baseline" else (out.name + "-rerun",)
    rerun_commands = [r"python .\scripts\benchmark\run_loading_eval.py --output-dir '" +
                      str(out.with_name(name)).replace("'", "''") + "'" for name in followup_dirs]
    lines = [
        "# FlashPeek 加载评估 · 固定基线口径", "",
        f"构建：`{header['preview_commit']}`。Windows {header['os']['DisplayVersion']} "
        f"`{header['os']['CurrentBuild']}.{header['os']['UBR']}`；{header['time']}；专用独立桌面；素材卷 `{header['fixture_drive']}`。", "",
        f"产品工作树有未提交变更：`{header.get('working_tree_build', False)}`。", "",
        "[逐轮 JSONL](baseline.jsonl) · [构建日志](build.log) · [准备日志](prepare.log) · "
        "[隔离构建日志](isolation.log) · [执行日志](benchmark.log)", "",
        *tests_section(out, header["preview_commit"]),
        "## 加载与峰值", "",
        "耗时列为中位数 / 最大值（观测数/总轮数），单位 ms；内存列为中位数 / 最大值，单位十进制 MB。"
        "非空读数全部纳入统计（包括慢样本与其他维度失败的样本）；无读数用 —，不补零。未满 20 个样本不报 P95。", "",
        "| 场景 | 验证 | 标题 | 内部 ready | 客户区像素 | 专用峰值 | 工作集峰值 |",
        "| --- | ---: | --- | --- | --- | --- | --- |",
    ]
    for lane, fixture in CASES:
        rows = groups[lane, fixture]
        metrics = [stat(rows, key, scale) for key, scale in (
            ("title_ms", 1), ("preview_internal_ready_ms", 1), ("client_pixels_ms", 1),
            ("peak_private_bytes", 1e6), ("peak_working_set_bytes", 1e6))]
        lines.append("| " + " | ".join([f"`{lane}` · `{fixture}`",
                     f"{sum(r['verified'] for r in rows)}/{len(rows)}", *metrics]) + " |")
    audit = next((row for row in data if row["type"] == "folder-audit"), {})
    lines += ["", f"宽目录计时轮仅核验协商首屏及有界条目；全部计时结束后在独立会话经真实请求核对 12 页、6,000 个顶层文件名和最终顺序："
              f"{'通过' if audit.get('verified') else '未验证'}。概览计数不替代分页。像素只验证客户区非均匀内容；"
              "同样不将普通文本、单页 PDF 或 Office 的非均匀像素当作逐字校验。多页 PDF、4K 和连切末张以已知色块判定。"
              "标题、ready 和像素不是彼此的替代指标。", "",
              f"连切末张 Win32 可见标题（旁路读数）：{stat(groups['burst', SWITCH[-1]], 'visible_title_ms')} ms。", "",
              "## 多页 PDF · 展开缩略栏并翻页/跳页", "",
              "| 操作 | 像素中位数 / 最大值 ms（捕获/尝试） | 专用 / 工作集峰值中位数 MB | 以 5 轮为分母 |",
              "| --- | ---: | ---: | ---: |"]
    pdf = groups["pdf-thumbnails", PDF]
    for label, _, page in PDF_ACTIONS:
        steps = [act for row in pdf for act in row.get("actions", []) if act["action"] == label]
        lines.append(f"| `{label}` → {page} | {stat(steps, 'client_pixels_ms')} | "
                     f"{show(median(steps, 'peak_private_bytes', 1e6))} / {show(median(steps, 'peak_working_set_bytes', 1e6))} | "
                     f"{sum(s['status'] == 'verified' for s in steps)}/{len(pdf)} |")
    lines += ["", "展开后首帧必须同时看到第 1 页和第 2 页缩略图色块。翻页每次等待目标色块，随后保持 100 ms；"
              "从第 3 页点缩略图跳到第 5 页，不发送全局输入。缺失操作表示前序阶段未验证，未假装执行。", "",
              "## 12 MP JPEG → 小文本 → 自然关闭", ""]
    recovery = groups["heavy-light-close", LIGHT]
    lines += [
        f"- 大图标题 / 内部 ready / 像素：{'；'.join(stat([r.get('heavy', r) for r in recovery], key) for key in ('title_ms', 'preview_internal_ready_ms', 'client_pixels_ms'))} ms。",
        f"- 同一 Runner 切换：{sum(r.get('same_runner') is True for r in recovery)}/{len(recovery)}；小文本耗时及整段树峰值见主表。"
        f"关闭请求 → 隐藏：{stat(recovery, 'dismiss_title_ms')} ms；"
        f"关闭请求 → 归零：{stat(recovery, 'dismiss_resources_ms')} ms；隐藏 → 归零：{stat(recovery, 'zero_after_hide_ms')} ms。",
        "- 曲线按轮保留约 25 ms 样本，原始 `timeline` 每列依次为相对采样时间 ms、阶段、专用字节、工作集字节、"
        "Runner PID、整棵树 PID、读数缺失 PID（后三列为数组）。"
        "归零需连续两个样本无进程资源，计算不含事后强制清理。", "",
        "| 阶段 | 专用 / 工作集 MB（中位数） | 样本轮数 |", "| --- | ---: | ---: |",
    ]
    phases = [("大图保持结束", [r["heavy_hold"] for r in recovery if "heavy_hold" in r]),
              ("小文本保持结束", [r["light_hold"] for r in recovery if "light_hold" in r])]
    for key in ("0.3", "2", "10"):
        phases.append((f"隐藏后 {key} s", [r["after_hide"][key] for r in recovery if key in r.get("after_hide", {})]))
    for label, rows in phases:
        lines.append(f"| {label} | {mem_pair(rows)} | {len(rows)}/{len(recovery)} |")
    lines += ["", "## 失败、采样和隔离", ""]
    all_rows = [r for values in groups.values() for r in values]
    counts = Counter(r.get("workflow_status", r.get("status")) for r in all_rows)
    lines.append(f"- 记录 {len(all_rows)}/{len(CASES) * TRIALS} 轮；验证通过 {sum(r['verified'] for r in all_rows)} 轮；"
                 f"状态分布 `{dict(counts)}`。")
    for row in all_rows:
        if not row["verified"] or row.get("forced_cleanup") or row.get("title_ms") is None:
            details = ", ".join(f"{s['action']}={s['status']}" for s in row.get("actions", []) if s["status"] != "verified")
            lines.append(f"- 第 {row['trial']} 轮 `{row['lane']}/{row['fixture']}`："
                         f"{row.get('workflow_status', row['status'])}；"
                         f"{row.get('failure_reason') or details or row.get('verification_issue') or ('缺标题' if row.get('title_ms') is None else '见原始记录')}；"
                         f"像素{'已验证' if row.get('client_pixels_ms') is not None else '未捕获'}；"
                         f"该轮强制清理 {row.get('forced_cleanup', 0)}。")
    lines += [
        f"- 独立桌面未切到前台；生产托盘 PID/创建时间前后一致：`{cleanup.get('production_trays_unchanged')}`；"
        f"隔离进程遗留：`{cleanup.get('test_processes_left')}`；强制清理合计：`{cleanup.get('forced_terminations')}`。",
        "- 固定种子交错 5 轮，同机热文件缓存，不人工清缓存；标题用历史 .NET 观察器，热重开用可见 HWND 枚举。"
        "PrintWindow 像素耗时含采集成本，不是显示器光学首帧。实际采样间隔与各轮最大值见 JSONL。",
        "- 同一采样周期先合计隔离进程树，再分别取全树专用/工作集的最大值；不加各进程异步峰值，"
        "不计监听待机或测试驱动。工作集可能重复计共享页；未跨采样点存活的极短进程可能漏采。",
        "- 沿用驱动 2.2 秒 ready 预算；4.5 秒只界定观察窗口和 PDF 像素等待，不替换产品超时。"
        "每轮核心加载同时读取像素，与历史报告另跑像素的结果分开比较。",
    ]
    if (out / "harness-calibration/baseline.jsonl").is_file():
        lines += ["- [校准原始记录](harness-calibration/baseline.jsonl)单独保留：初版驱动误把 5,000 项概览上限当成 6,000 项分页总数，"
                  "且首次 PDF 动作包含 UIA 初始化；正式口径改为采集分页总数并在测量前初始化 UIA，之后整组重新测量。"]
    lines += [
        "", "## 一步复跑", "",
        "在对应版本的仓库根目录运行（保留同一套 `scripts/benchmark/`，输出目录须是新的或为空）：", "",
        "```powershell",
        *rerun_commands,
        "```", "",
        r"按当前要对照的版本任选一条，每次用 `D:\Apps\NSH\bin\nsh.exe` "
        "新建便携包、隔离副本、驱动与固定合成素材；不依赖 dist，不安装或更新产品。"
        "依赖见 `scripts/benchmark/requirements.txt`。", "",
    ]
    (out / "summary.md").write_text("\n".join(lines), encoding="utf-8")


def checked(command, log):
    with log.open("wb") as stream:
        subprocess.run(list(map(str, command)), cwd=REPO, stdout=stream,
                       stderr=subprocess.STDOUT, check=True, creationflags=subprocess.CREATE_NO_WINDOW)


def main(out):
    out.mkdir(parents=True, exist_ok=True)
    for name in ("baseline.jsonl", "build.log", "prepare.log", "isolation.log", "benchmark.log", "summary.md"):
        if (out / name).exists():
            raise SystemExit("Choose a fresh benchmark output directory")
    head = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=REPO, text=True).strip()
    product_dirty = bool(subprocess.check_output(
        ["git", "status", "--porcelain", "--", "app", "windows", "updater", "assets",
         "scripts/Build-Preview.ps1", "scripts/Build-PreviewMedia.ps1", "scripts/PreviewNativeBuild.ps1"], cwd=REPO))
    # No build on top of a user's install, existing dist, or prior baseline.
    with tempfile.TemporaryDirectory(prefix="preview-load-") as scratch:
        work = Path(scratch)
        ps = ["pwsh", "-NoProfile", "-File"]
        checked([*ps, REPO / "scripts/Build-Preview.ps1", "-NshExe", NSH,
                 "-OutputDir", work / "package"], out / "build.log")
        checked([*ps, HERE / "Prepare.ps1", "-Workspace", work / "bench", "-Python", sys.executable], out / "prepare.log")
        checked([*ps, HERE / "Prepare-Isolated.ps1", "-Workspace", work / "bench",
                 "-PackageDir", work / "package/FlashPeek"], out / "isolation.log")
        make_fixtures(work / "bench" / "fixtures")
        env = os.environ.copy()
        os.environ.pop("FLASHPEEK_WARM_STANDBY_MS", None)  # Use production default, not a caller tuning override.
        try:
            worker = [sys.executable, Path(__file__).resolve(), "--output-dir", out, "--worker", work, "--head", head]
            code = on_private_desktop(worker + (["--product-dirty"] if product_dirty else []), REPO)
        finally:
            if "FLASHPEEK_WARM_STANDBY_MS" in env:
                os.environ["FLASHPEEK_WARM_STANDBY_MS"] = env["FLASHPEEK_WARM_STANDBY_MS"]
        if (out / "baseline.jsonl").is_file() and (out / "baseline.jsonl").stat().st_size:
            report(out)
            # The generator is trusted repository code, never a script from a
            # writable archive. Incomplete/foreign runs cannot yield a comparison.
            if out.name == "step3-scheme-b":
                from compare_loading_steps import STEPS, compare
                if all((out.parent / name / "baseline.jsonl").is_file() for name in STEPS[:-1]):
                    print(compare(out.parent))
        if code:
            raise SystemExit(f"Private worker failed ({code}); see {out / 'benchmark.log'}")
        results = [json.loads(line) for line in (out / "baseline.jsonl").read_text(encoding="utf-8").splitlines()]
        if (sum(r.get("verified") is True for r in results if r["type"] == "trial") != len(CASES) * TRIALS or
                not any(r["type"] == "folder-audit" and r.get("verified") is True for r in results)):
            raise SystemExit(f"Incomplete workflow verification; see {out / 'summary.md'}")
        if out.name == "step4-scheme-b-full":
            from compare_loading_steps import compare_four
            print(compare_four(out.parent))
    print(out / "summary.md")


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--output-dir", type=lambda x: Path(x).resolve(), required=True)
    cli.add_argument("--worker", type=Path, help=argparse.SUPPRESS)
    cli.add_argument("--head", help=argparse.SUPPRESS)
    cli.add_argument("--product-dirty", action="store_true", help=argparse.SUPPRESS)
    cfg = cli.parse_args()
    if cfg.worker:
        with (cfg.output_dir / "benchmark.log").open("x", encoding="utf-8") as log, redirect_stdout(log), redirect_stderr(log):
            try:
                run_cases(cfg.output_dir, cfg.worker, cfg.head, cfg.product_dirty)
            except Exception:
                traceback.print_exc()
                raise SystemExit(1)
    else:
        main(cfg.output_dir)
