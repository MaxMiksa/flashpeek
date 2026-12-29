# Preview v1.1 · Windows 预览统一度量

当前版本为 2026-12-29 的首版基线加定向补测。用于 README 与竞品对照，和 CI 启动、窗口标题及内部提交耗时分开记录。

[当前公开读数](benchmarks/preview-v1/current.csv) · [逐次补测](benchmarks/preview-v1/recheck-trials.csv) · [冻结 v1](benchmarks/preview-v1/public.csv) · [首轮明细](benchmarks/preview-v1/trials.csv) · [采集脚本](../scripts/benchmark/unified_desktop.py) · [DXGI 观察器](../scripts/benchmark/bench_capture.cpp)

为避免对旧提交链接的依赖，FlashPeek 的构建标识用 `native/` 源码树编号 `native:e21b4e9` 表示，可用 `git rev-parse HEAD:native` 核对前七位。此标识不代表发布版、编译参数或采集脚本版本。仅更新标识，原始测量值、批次与统计方法不变。

## v1.1 定向补测

首轮有 20 个「产品 × 静态文件」组合缺少有效的正文或私有内存中位数。仍使用同一电脑、同一文件和同一软件版本，对 WinQuickLook 的 9 项、QuickLook 的 3 项、PowerToys Peek 的 8 项各测 3 次。其余组合没有重跑。

60 次正式补测新增 **8 项正文耗时和 9 项私有内存中位数**。44 个静态文件组合中，取得正文中位数的从 25 个增至 33 个。四款都取得正文和内存读数的样本为 1,400 行 TS、32 MiB 日志和 12 MP PNG。

- QuickLook 确认了长 Markdown 正文（763.88 ms）。WinQuickLook 的 32 MiB 日志补齐了按键后 500 ms 的私有内存（458.59 MiB）。
- Peek 新增 7 项正文读数。32 MiB 日志两次分别用时 10.48 秒和 9.43 秒，第三次 19 秒内未弹窗。大型 XLSX 只有一次有效，未计算中位数。

- 原版总超时 3 秒，窗口出现后采集 1.2 秒。补测默认分别延长到 8 秒和 4 秒。Peek 第一次补测中焦点被外部处理器接管，未完成的批次不计入汇总；重启后对其 8 项从头测量，Office 排到每轮末尾，CSV、DOCX、XLSX 的上限分别为 10 秒和 6 秒，32 MiB 日志为 19 秒和 15 秒。窗口出现后的采集仍受总超时限制。逐次参数见 timeout_ms 和 reference_ms。无窗口的试次不以超时时间代替延迟。
- Peek 打开大文件后会保留 WebView 等进程，且本机部分 Office/CSV 使用外部处理器。内存是按键后 500 ms 的整棵 Job 进程树，包含前次残留和宿主，但不含树外组件，不能视为单文件独占。Peek UI 重启后也可能在 500 ms 时尚未显示。窗口内嵌子控件需要同时核对所属顶层窗口。
- 仍在按键后约 60 ms 松键，但改由独立线程发送，避免键盘钩子阻塞 500 ms 采样。核验 QuickLook 和 Peek 的窗口时，改用可见客户区内部采样，避免只拿到黑色窗口截图。
- current.csv 的 batch 列标记原始 v1 或 recheck。补测行整行取该组合最新的 3 次尝试，不拼接两个批次、不从 6 次里挑最优值。两批的观察时长、打开顺序和缓存历史不同；内存是当时的进程树快照，不是单文件增量。整批内核峰值只在原始批次内解读。
- 未弹窗、仅属性卡、内容无法确认或有效次数不足 2 次不作成功排名。Markdown 仅显示源文时，另列 source_ms，不计入排版正文。精简图只展示四款均有有效耗时和私有内存读数的样本。静态文件取正文上屏时间（body_ms），4K MP4 单独比较首个非空预览画面（first_ms），不计播放启动。折叠图表保留全部 12 个文件。
- 不使用旧窗口标题读数或历史工作集补空。未弹窗不自动等同于不支持。

## 首版基线 · 2026-12-29

Windows 11 build 26300，Ryzen 9 7845HX，约 32 GB RAM，2560 × 1440、100 Hz。同机依次测试，未清系统文件缓存。每款 12 个文件 × 3 次，含 11 个静态文件和 1 个 4K 视频；试跑和额外内容核验不并入统计。下表仅展示公开组。**正文覆盖数是本机符合本次判定的样本数，不是格式支持清单。**

| 产品 | 待机工作集 / 私有 MiB | TS 正文 ms | PNG 正文 ms | 正文有效文件 | 整批 Job 峰值 MiB |
| --- | ---: | ---: | ---: | ---: | ---: |
| FlashPeek native:e21b4e9 · Smart 探针 | 0.156 / 1.836 | 23.26 | 58.27 | 11/11 | 105.566 |
| QuickLook 4.5.0 便携版 | 113.547 / 85.914 | 378.49 | 379.96 | 8/11 | 1,193.723 |
| WinQuickLook 3.11.11 本地构建 | 107.738 / 81.098 | 78.97 | 138.60 | 3/11 | 1,055.957 |
| PowerToys Peek 0.97.2（含宿主） | 159.215 / 85.148 | 611.51 | 184.39 | 3/11 | 1,499.176 |

TS 与 PNG 是四款都取得可用正文读数的两个样本。整批峰值包含视频和失败尝试，受顺序、缓存、宿主与重启影响，不是单个静态文件的峰值。不同产品不能各选自己的有效样本算总体排名。

- FlashPeek：使用测试副本接收带标记的 Space，36 次均为热态。小文本正文 23.61 ms；11 个静态文件的正文中位数 29.23 ms，按键后 500 ms 私有内存中位数 4.488 MiB。视频仅测预览，不测播放启动。
- QuickLook：DOCX、XLSX 为属性卡；Markdown 的窗口缩略图无法确认正文。日志是分段预览，不代表全文已加载。
- WinQuickLook：官方源码 be31e72 的 x64 Release 本地构建，禁用遥测初始化和开机启动菜单，非商店包。18 次未观察到窗口，TAR.GZ 为属性卡，Markdown 仅有源文。
- PowerToys：仅计入 Job 内进程。使用其 Space 模式，资源管理器加载后切回一次前台使快捷键生效。正式批次 11 次没有观察到窗口，且 Peek UI 曾重启。原生窗口抓图返回黑图，因此另用同文件客户区画面核验。**verified-file** 表示额外核验确认能显示该文件且原试次有对应标题和有效 DXGI 序列，不等于每个原始帧都有人眼确认；只用正式批次的时间。TS 和 TAR.GZ 各 2 次有效，PNG 3 次。PDF、Office、日志等未核实正文，不发布速度。不能把该批次解释为稳定运行时的纯渲染性能。
- 采样质量：QuickLook 日志有 1 次、WinQuickLook 日志有 2 次超出 500 ms 采样容差，后者不列该项。两款日志的采样最大间隔分别达到约 510、684 ms；逐次读数见 max_gap_ms，不能据此声称捕获短时峰值。使用整批内核高水位检查量级。

## v1 指标合同（v1.1 的差异见上文）

| 项目 | 固定口径 | 不代表 |
| --- | --- | --- |
| 冷态待机 | 每款单独启动；资源管理器和桌面不在前台，尚未打开文件。启动后等 5 秒，再间隔 250 ms 取 3 次工作集和私有内存的中位数 | 与预热状态同时成立的内存 |
| 首个非空画面 | 从发送空格键按下事件前的 QPC 时间戳，到目标预览客户区首个非空 DXGI 桌面帧 | 正文、首张高清图或可交互 |
| 正文上屏 | 同一起点，到有效正文区域首次持续匹配各自参考帧至少 90% 的桌面帧 | 原文件像素级正确、所有页面加载完成或同等渲染质量 |
| 打开内存 | 按键后 500 ms 取进程树私有字节及工作集。记录采样起始时间；不在 500–510 ms 的本项无效 | 等到文件加载完成后再测，或整个过程峰值 |
| 打开采样峰值 | 每次按下至约 1,500 ms，按 5 ms 目标间隔采 301 次，同一采样内先合计进程树私有字节，再取最大值。保留最大实际采样间隔 | 连续峰值；采样之间可能遗漏尖峰 |
| 整批内核峰值 | 每款独立 Windows Job，自进程启动至完成全部 36 次尝试的 PeakJobMemoryUsed，含启动、切换与关闭 | 单文件峰值，或各进程历史峰值相加 |

所有内存用 MiB（2²⁰ 字节）。工作集相加会重复计算共享驻留页。Job 从挂起创建的主进程开始计入其子进程，不计资源管理器、观察器、独立系统服务或无法归入 Job 的外部进程。PowerToys 计入共享宿主及 Peek UI，故不是只开关 Peek 的增量。FlashPeek 的两种状态分别取 Smart 冷态托盘和资源管理器预热后的热打开；不得把两者描述成同时测得。

### 桌面帧判定

1. 使用同一个真实的 Windows 资源管理器窗口，逐个选中合成文件，确认前台、单选路径和修饰键；停留 100 ms，等待观察器 READY。按键是带测试标记的合成输入，按住约 60 ms；起点不含键盘硬件和选择文件的时间。FlashPeek 用隔离探针接收该键并验证 warm，不改变已安装产品的输入策略。
2. DXGI Desktop Duplication 记录目标进程首个可见预览客户区，95 × 95 网格。用 LastPresentTime，不用进程可见时间、标题、内部绘制或观察器读回完成时间。首个非空按稀疏网格颜色差异/色度超过 12 判断，可能含边框、过渡动画或占位。
3. 自发现窗口起观察约 1,200 ms，总超时 3,000 ms。以各自最后观测帧为参照，避开上下工具区和左右边缘，主体切成四块。与右邻或下邻任一 RGB 通道差值超过 26 的点计为高对比点；每块至少 12 点，至少两块有效。候选与参照客户区位置尺寸须一致，每个有效块至少 90% 的点各通道误差不超过 12。
4. 取最后一段始终达标序列的起点，至少要有一个不同时间的后续帧确认。末帧仅匹配自己、无窗口、空白、错误、属性卡、错文件不算正文；检查测试窗口缩略图和文件名。Markdown 只显示源文、动态视频或海报不参加正文排名。静态提示也可能稳定，不能跳过内容核验。测量的是桌面呈现而不是屏幕发光。

### 统计与发布

- 12 个固定样本，各产品相同顺序（随机种子 175 连续洗牌），同一常驻会话 3 轮。首轮也算，不删除慢值。每指标每文件至少 2 次有效才报中位数，跨文件比较只用对应产品共同有效的同一组文件，文件等权。不得把缺失、失败或不支持记 0，也不凭三次尝试报告 p95。100 Hz 下一帧约 10 ms，亚帧差异不宣传显著领先。
- 汇总 CSV 的 n 是尝试数，body_n 是有效正文数，status 列分组计数。逐次 CSV 的 n 是试次，job_high_mib 是截至该次的整批内核高水位。逐次表保留失败尝试的资源读数，不将这些读数当成打开成功的成本。原始时间序列与缩略图留在本机 dist/space-trace/v1/baseline，不发布用户桌面图像。
- README 只展示 FlashPeek、QuickLook、WinQuickLook、PowerToys Peek。公开图只读 current.csv；public.csv 是冻结的 v1 基线。版本优化时保留固定竞品基线；换机器、系统/刷新率、竞品版本、样本或判定方法时重测相关产品并另立基线，禁止静默覆盖 v1。

## 复跑步骤（交互式 Windows 桌面，非自动 CI）

1. Windows 11 前台会话，先通知用户暂停键鼠。确认没有其他会响应合成空格的预览器、弹窗或正在编辑的内容。只使用本项目生成的本地文件。不要在远程会话、锁屏或用户工作中抢焦点。
2. 仓库根目录运行下列准备命令。已有相同样本时复用，不改写用户目录。工具需要项目原生构建环境、FFmpeg、Python 及 pywin32、pywinauto、psutil、Pillow。第一组 7 个样本来自 fixtures.py，另 5 个来自 test-data，精确文件名见采集脚本 FILES。

    ```powershell
    python scripts/benchmark/fixtures.py dist/space-trace/fixtures
    ./scripts/Generate-TestDataset.ps1
    python scripts/benchmark/prepare_space_trace.py
    ./scripts/benchmark/Build-BenchCapture.ps1 -OutputDir dist/space-trace/v1/capture
    ```

3. 用独立 Job 启动测试程序，每个产品先加 `--smoke` 在独立输出目录试跑 PNG 和 TS，结束后重新启动正式批次。以下为 FlashPeek 示例；输出目录必须不存在。不要用正式版替代 SpaceProbe。其他产品传入对应的实际 exe，PowerToys 传宿主，启用 Peek、关闭快捷面板及其他常驻工具，结束恢复原配置并通知用户可以继续操作。不走文件直传、CLI 直开或伪造热键回调。前台异常应停止，排除干扰后从该产品首轮重新开始。

    ```powershell
    python scripts/benchmark/unified_desktop.py --desktop-exclusive --exe dist/space-trace/bin/SpaceProbe.exe --output dist/space-trace/v1/baseline/f
    ```

4. 在本机 baseline 下按 f、k、w、p 分别存放 FlashPeek、QuickLook、WinQuickLook、PowerToys Peek 的四个独立批次（顺序和构建见 export_unified.py）。每批含 meta.json、raw.jsonl 和窗口缩略图。人工核对每个文件的 3 张缩略图，在 baseline/review.json 写入按产品代号、完整文件名两层索引的判定值，允许按轮次写长度为 3 的数组。ok 为可读正文，video 为视频，source 为排版降级源文，metadata 为属性卡，error 为错误或空白，unverified 为无法核实，verified-file / video-file 为同文件另行核验静态 / 视频预览，no-window 为未显示；无窗口由脚本自动剔除。示例片段：`{"f":{"small.txt":"ok","video-4k.mp4":"video"}}`。
5. 冻结首版时运行 `python scripts/benchmark/export_unified.py`。补测使用同一采集命令，QuickLook 和 WinQuickLook 分别加 `--recheck`，输出到 `dist/space-trace/v1/recheck/k` 和 `dist/space-trace/v1/recheck/w`。Peek 的完整加长批次使用 `--extended`，将同一观察器编译到 `dist/space-trace/v1/extended-capture`，输出到 `dist/space-trace/v1/extended/p`。复核三款的截图，在 recheck 下按相同结构写 review.json，运行 `python scripts/benchmark/export_recheck.py --extract` 导出逐次记录与当前读数。
6. 仅从仓库里的已审核数据重新生成公开页：依次运行 `python scripts/benchmark/export_recheck.py` 和 `python scripts/benchmark/generate_comparison_charts.py`。无需桌面或本地采集记录。新版测试应另存批次，不覆盖原始基线。
