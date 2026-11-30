# Windows 文件预览基准 · v1

比较 Preview、QuickLook 和 PowerToys Peek。目标是回答三个不同的问题：**平时占多少、何时看到正确内容、持续使用会不会变慢或吃内存**。不把它们合成一个总分。

第一份可复用基线：[2026-11-28 三方对照及原始记录](benchmarks/windows-2026-11-28.md) · [优化前后实测对照](benchmarks/windows-2026-11-28-after.md)。

同机补测：[WinQuickLook 的资源管理器快捷键、复跑方法及原始数据](benchmarks/windows-2026-11-30-winquicklook.md)；复用同一素材生成器，单列快捷键到窗口标题的读数。

## 固定场景

| 场景 | 固定素材 | 必须区分 |
| --- | --- | --- |
| 常用文本 | 2.5 KiB UTF-8 中英文文本、1,400 行 TypeScript | 有正文、是否高亮；编码错误不能算成功 |
| Markdown | 740 个含共享引用的段落、一个 600 行表格 | 排版与纯文本降级分别记录 |
| 超大文本 | 8 MiB、32 MiB 日志 | 完整、截断、只显示属性分别记录 |
| 图像 | 小透明 PNG、1200 万像素 JPEG、1200 万像素透明 PNG、2400 万像素 JPEG、带 EXIF 旋转的 JPEG | 正确图像、降分辨率、拒绝；透明度和方向不得丢失 |
| 连续切换 | 六张不同的 1200 万像素 JPEG，有可辨识编号；300 ms 发一次 | 确认最后一张、旧内容是否挡住最终内容、峰值内存 |
| 媒体、文档 | 4K MP4/H.264、单页 PDF | 封面和播放不是同一功能；只显示属性不等于预览 |
| 失败路径 | 破损 PNG、不可识别二进制 | 拒绝、属性回退、空白、超时、崩溃分别报告 |

素材由 [fixtures.py](../scripts/benchmark/fixtures.py) 生成，只用本机合成文件，不含用户数据。图片里的编号和文字首行是内容校验标记。媒体、过限素材和无法提供等价内容的样本不参与速度胜负；可另报资源代价。

## 固定读数

| 维度 | 怎么量 |
| --- | --- |
| 空闲内存 | 无预览、快捷键可用时，记录**专用内存**与**工作集**，区分预览专属进程和共享宿主。打开后再关也测，不拿未启用的模块当作零占用。Preview 两项上限各为 10,000,000 字节。 |
| 首次打开 | 分三条：进程未运行但缓存已热；按产品正常驻留后的第一次；登录后首次（另做，不人为清缓存）。桌面主指标是按键释放到**第一帧正确内容**；自动化另记命令发出到窗口标题匹配的时间，不能当作主指标。 |
| 重开与关闭 | 同一个文件自然关闭再重开两次。记录关闭反馈和关闭后 0.30 秒残留；若要判断延迟释放，再看 2 秒、10 秒。禁止用强制结束假装实现自然回收。 |
| 连续切换 | 同样六个文件、同样节奏；量最后一项延迟，逐个检验顺序和内容，记录被取消或误显示项。优先用同一个窗口。命令接口需要重新建多个窗口时，单列，不混排名。 |
| 使用中内存 | 近 25 ms 采样专属进程树，包含能采到的短命解码器和 WebView 子进程。按**整条预览链的总峰值**验收（含单次打开、超时取消和连续切换重叠），报峰值专用内存、峰值工作集、显示后约 0.85 秒的样本和退出残留。工作集求和可能重复计算共享页；短瞬时峰值可能漏采。 |
| CPU 与 I/O | 报同一打开与观察区间的进程 CPU 时间（多核可累计超过墙钟时间）、逻辑读写字节；短命进程退出前没采到的值、以及已运行的宿主开销不推算。逻辑读不等于物理磁盘读，也不是文件读取量。 |
| 质量与可用性 | 正常预览／可降级／不支持或超限提示／处理失败／已取消／草稿拦截／超时／崩溃分开，不拿标题匹配计成功率。验证滚动、透明和 **方向（含 EXIF 1–8 与竖屏视频）× 尺寸 × 是否缩放** 的像素级方向矩阵，及关闭后的窗口和进程状态。编辑、保存、PDF、视频等功能差异作为独立结果。 |
| 稳定性 | 同一版本与机器、固定设置，**保持生产超时口径（2.2 秒，不在测试驱动里放宽超时）**，报告每个样本数、成功率、中位数、最大值；至少 20 个成功样本才报 P95。保留原始记录，保留失败与异常慢样本，并记录失败阶段与原因归因。 |

默认试验不重启电脑、不清空系统缓存，不改变安全设置。GUI 首帧对照使用同一资源管理器窗口、同一文件夹和同一显示器；竞品各自运行，不同时注册空格。用至少 120 fps 的外部录制或等效的高分辨率方法，同时记录触发和第一帧含有正确正文、图片或视频画面的时刻，空窗和加载动画不算。随机交错产品顺序。不能采集的维度写 **未测**，不能用窗口标题、应用自己的 `ready` 或资源使用量反推屏幕首帧。

## 复跑自动化部分

Windows 11 x64，电源和显示设置保持不变。需要 Python 3.11+、[Python 依赖](../scripts/benchmark/requirements.txt)、Node、FFmpeg，以及 [Preview 构建工具链](../README.md#build-on-windows)。取 [QuickLook 4.5.0 官方便携包](https://github.com/QL-Win/QuickLook/releases/tag/4.5.0)，Peek 使用本机安装的 [官方命令行入口](https://learn.microsoft.com/en-us/windows/powertoys/peek#use-peek-from-the-command-line)。

```powershell
$bench = Join-Path $PWD '.validation-runtime/benchmark-v1'
./scripts/benchmark/Prepare.ps1 -Workspace $bench `
  -HostRepo 'D:/Max/Projects/Dev/external host' -HostRef beba83f `
  -PreviewRef e27bbbd -QuickLookArchive 'D:/Download/QuickLook-4.5.0.7z' `
  -NshExe 'D:/Apps/NSH/bin/nsh.exe'

$peek = Join-Path $env:LOCALAPPDATA 'PowerToys/WinUI3Apps/PowerToys.Peek.UI.exe'
python scripts/benchmark/run.py run --workspace $bench --fixtures "$bench/fixtures" `
  --preview "$bench/package/Preview/Preview.exe" `
  --bridge "$bench/bridge/src/interface/workspace_tree/preview-bridge.cjs" `
  --quicklook "$bench/quicklook/QuickLook.exe" --peek $peek `
  --preview-listener 'D:/Apps/Preview/PreviewHotkey.exe' `
  --preview-commit e27bbbd --bridge-commit beba83f --quicklook-version 4.5.0 --peek-version 0.97.2 `
  --output "$bench/run.jsonl" --trials 5
python scripts/benchmark/run.py summary "$bench/run.jsonl"
```

- 试验开始前关闭已有预览窗口；以提交快照构建 Preview，仅改变应用 ID 和临时文件作用域，生产 Preview 不接收这些请求。计时走真实 external host 文件准备流程，不把准备成本挪到计时之前。其已运行的 Node 宿主不计入进程树内存；Explorer 的独立快捷键监听器单独读数。
- QuickLook 不安装、不设开机项；只在便携配置中关闭自动更新检查，显示任务栏项以便统一观察标题。Peek 使用预先安装的本机版本和直接命令，不启用系统快捷键。已运行的 PowerToys 共享宿主不计入 Peek 专属进程；该设置下不测 Peek 快捷键待机占用。
- 随机化每轮的应用和素材顺序，记录同机热文件缓存条件。每轮 QuickLook 仅预启一次，后续结果包含缓存和保留内存；`reopen` 是同文件专用的热重开。`cold` 只保证新预览进程，不等于开机首次。Peek 直接命令没有公开的关闭／替换接口，自动化不把强制结束算作关闭，也不并排发多个进程冒充切换。
- 输出逐次 JSONL，原始单位毫秒与字节。在日志中 `title` 只表示观察到文件名对应的窗口，`rejected` 只表示 Preview 的接入层没有交给此渲染器；不代表上游回退软件不能打开。`preview_internal_ready_ms` 只用于 Preview 自己的回归对照。
- 人工核验可在同一组参数后添加 `--apps Preview --inspect orientation.jpg` 或 `--apps Peek --inspect small.txt`，改用新的输出文件。它保留窗口并记录标题和自然关闭时间线。只有安装版本确实支持多文件命令行时，才向 Peek 一次传入六个文件；0.97.2 只接受最后一个路径，原生切换要走资源管理器。人工确认像素内容，不把快照 API 或键盘注入的周转时间冒充物理按键到屏幕首帧。
- 对 Peek 0.97.2，可另用 `--apps Peek --peek-resident-runner <已运行的 PowerToys PID>` 采集待机 UI。它按[该版模块启动参数](https://github.com/microsoft/PowerToys/blob/v0.97.2/src/modules/peek/peek/dllmain.cpp)只启动等候事件的 UI，确认 Runner 与 Peek 来自同一安装路径；不启用全局快捷键、不发送预览事件、不动 Runner。此值不包含 Peek 给共享 Runner 增加的内存。

## 大版本 GitHub Actions 自动对照

在 GitHub 的 **Actions → FlashPeek Benchmark → Run workflow**（选择 `main`）填写：
- **baseline**：上一版的 tag 或 SHA，例如 `v0.2.0`。
- **candidate**：新版 tag、同仓库分支或 SHA；留空时比较本次工作流选择的提交。
- **trials**：默认 20，最多 40。日常提交不会自动跑分，也不会自动发版。

同一台 GitHub 托管 Windows runner 比较两个版本的原生后端；只生成一套合成素材。先各预热一轮，再打乱文件顺序、逐用例交替 A/B 与 B/A。Actions Summary 提供每个用例的 p50/p95、配对差值及可比样本数；**FlashPeek-Benchmark** artifact 保存逐次数据、两版 SHA、素材和可执行文件的 SHA-256、环境信息与 Markdown 报告。超时或不同输出不会当成性能提升。回退预警只作复测提示，不是发版门禁。

该流程计时的是后端进程启动、请求准备及回收，不测资源管理器、托盘、首屏、播放或整条进程树的内存。后者仍使用上面的独立 Windows 桌面基准。旧版必须支持当前的 `RequestTests --inspect` 接口；不兼容的历史版本会在构建或验证阶段明确失败。旧媒体构建脚本使用 C++17 时，临时以 C++20 适配托管 Windows SDK（不修改源代码或 tag）。默认重跑指定旧版，不直接拿另一台机器或过期的 artifact 做对比。

### 托管桌面档

同一个手动入口可以选择 `backend`、`desktop` 或 `both`。桌面档在同一台托管 Windows x64 runner 的交互桌面上构建两个提交的便携版，分别在临时副本内启用受限测试 Space。没有改变正式版的键盘规则。只在有前台 Explorer 测试窗口时发送按键，必须在真实截图里找到各素材指定的色块。

首版桌面档使用两种合成 PNG，交错执行旧→新、新→旧。运行报告分别保留 Space 到验证画面的耗时、打开期间采样峰值、托盘待机和关闭后采样，以及关闭方式。它不是全格式或实体键盘基准；不要与 CLI 首屏或旧竞品报告混算。桌面档暂支持采用 FlashPeek 包名且原生监听器结构兼容的提交；更早标签可以用后端档。跑分 artifact 的原始数据可另行归档，工作流不会自动提交数据、触发其他对照或发版。
