# FlashPeek 同行设计调研

对照的是源码与官方说明，不是新跑分。FlashPeek 原调研基线 `dba8960`、QuickLook `48f37a3`、PowerToys Peek `abe9f4e`。GNOME Sushi `78425ca` 仅作为生命周期设计参照，不做跨操作系统性能排名。已有的 [Windows 历史跑分](https://github.com/MaxMiksa/flashpeek/blob/966e8d813d0e90084fcf9127287f45e3784a20c1/docs/benchmarks/windows-2026-11-28-after.md) 与 [WinQuickLook 记录](https://github.com/MaxMiksa/flashpeek/blob/966e8d813d0e90084fcf9127287f45e3784a20c1/docs/benchmarks/windows-2026-11-30-winquicklook.md) 使用不同版本、入口或指标，不能拼成排名，更不能当作这些改动的收益。

下文的落地状态以 `886932f` 为准；优先级保留原调研排序，不代表待办顺序。

## 功能：优先借鉴什么

| 优先级 | 功能 | 落地状态与边界 |
| --- | --- | --- |
| 高 | 像 [Microsoft Peek](https://learn.microsoft.com/en-us/windows/powertoys/peek) 一样在选中的多个文件间切换 | 已验证：资源管理器从焦点项开始，按视图顺序在选区内循环，每次只加载一项；未保存草稿阻止切换，切换失败保留当前项。桌面不捕获多选。 |
| 中 | 可改预览快捷键 | 已验证：托盘可改键、暂停、恢复或重置为默认空格；焦点限制不变。 |
| 中 | 只读 SQLite 表预览 | 已验证：每表最多 200 行、16 列；BLOB 只显示大小，不接受用户 SQL，不写库。 |
| 中 | 内容变动后重新读取 | 可参考 [QuickLook 选项](https://github.com/QL-Win/QuickLook/blob/48f37a3/OPTIONS.md)。已验证：无修改或只读时自动重载，有草稿时暂停保存并提示，源文件不可用时保留旧预览。外部宿主须按[协议](host-protocol.md#live-source-changes)启用通知。 |
| 低 | IPYNB、Graphviz 等专用格式 | 已验证：只读 IPYNB v4 显示单元格和已保存的输出，不启动内核；Graphviz 未落地。[同行扩展](https://github.com/QL-Win/QuickLook.WebPlugins) 证明存在需求，不证明应把整个插件体系或更多 shell 集成带进来。 |

## 各格式：当前路径、启发和验证

### 图片与 SVG

- [QuickLook 的图像路径](https://github.com/QL-Win/QuickLook/blob/48f37a3/QuickLook.Plugin/QuickLook.Plugin.ImageViewer/AnimatedImage/Providers/NativeProvider.cs#L41-L128) 按视口和 EXIF 方向选择解码尺寸，先出缩略图，再按需切换完整图。尺寸提示不是绝对内存上限。[Peek](https://github.com/microsoft/PowerToys/blob/abe9f4e/src/modules/peek/Peek.FilePreviewer/Previewers/MediaPreviewer/ImagePreviewer.cs#L96-L181) 反而优先完整图，失败后才走 [Shell 缓存](https://github.com/microsoft/PowerToys/blob/abe9f4e/src/modules/peek/Peek.FilePreviewer/Previewers/Helpers/ThumbnailHelper.cs#L50-L87)，不强制实时生成；[SVG 交给 WebView2](https://github.com/microsoft/PowerToys/blob/abe9f4e/src/modules/peek/Peek.FilePreviewer/Previewers/WebBrowserPreviewer/WebBrowserPreviewer.cs#L113-L169) 可作复杂矢量兼容性对照，不能由此推断内存。
- **已采用：静态图直接显示。** 首张静态图不再等待 170 ms 淡入；这是显示路径提速，不是解码耗时减少。小型合格 JPEG/PNG 直接暂存，大图仍按方向、透明度和尺寸上限生成预览。
- **20 轮对照后未采用：** 透明图改用无压缩 PNG 中间文件、以 Shell 缩略图占位。保留现有透明 PNG 编码和真实内容首屏，不将占位图出现视为内容首绘。

### PDF

- QuickLook [将文档读到 MemoryStream](https://github.com/QL-Win/QuickLook/blob/48f37a3/QuickLook.Plugin/QuickLook.Plugin.PDFViewer/PdfDocumentWrapper.cs#L24-L55)，[回收缩略图列表容器](https://github.com/QL-Win/QuickLook/blob/48f37a3/QuickLook.Plugin/QuickLook.Plugin.PDFViewer/PdfViewerControl.xaml#L25-L68)，但 [页渲染有全局锁](https://github.com/QL-Win/QuickLook/blob/48f37a3/QuickLook.Plugin/QuickLook.Plugin.PDFViewer/PdfPageExtension.cs#L29-L66)。Peek 的包装层把 PDF 交给 WebView2，不能证明其内部如何分页或释放内存。
- **已采用：** 缩放窗口时保留旧画面，待尺寸稳定后再渲染。PDF 缩略图按 DPI 分档经 20 轮对照未采用；保留固定上限的小缩图、前景优先、取消和短文档租约。

### Markdown、文本与代码

- [QuickLook 文本](https://github.com/QL-Win/QuickLook/blob/48f37a3/QuickLook.Plugin/QuickLook.Plugin.TextViewer/TextViewerPanel.cs#L331-L405) 设 5 MiB 上限、0.5 MiB 后关闭高亮；[Markdown 另走整文件读取](https://github.com/QL-Win/QuickLook/blob/48f37a3/QuickLook.Plugin/QuickLook.Plugin.MarkdownViewer/MarkdownPanel.cs#L65-L103)。[Peek](https://github.com/microsoft/PowerToys/blob/abe9f4e/src/modules/peek/Peek.FilePreviewer/Previewers/WebBrowserPreviewer/Helpers/ReadHelper.cs#L15-L60) 有界检测编码，再回卷分块解码，但仍累积完整字符串。
- 保留 FlashPeek 160 KiB / 4,000 行首屏限制、对齐编码边界的日志分页、Markdown 可视区渲染。值得单测的是长 ASCII 前缀之后才出现非 ASCII 的编码准确性，不是扩大默认加载上限；包括跨页码点、超长单行、代码块和目录定位。

### SQLite 与 Jupyter Notebook

- SQLite 只读浏览实际数据表，不恢复依赖 WAL 或日志的数据库；需要时由写入应用导出独立副本。
- IPYNB v4 最多读取 4 MiB、显示前 200 个单元格；可读 Markdown、代码及保存的文本、错误和 PNG/JPEG 输出，不加载活动 HTML 或外部图片。

### Office

- [Peek](https://github.com/microsoft/PowerToys/blob/abe9f4e/src/modules/peek/Peek.FilePreviewer/Previewers/ShellPreviewHandlerPreviewer/ShellPreviewHandlerPreviewer.cs#L81-L168) 利用进程外 Shell handler 和 CLSID factory 缓存，并在 [关窗时清理](https://github.com/microsoft/PowerToys/blob/abe9f4e/src/modules/peek/Peek.FilePreviewer/Previewers/ShellPreviewHandlerPreviewer/ShellPreviewHandlerPreviewer.cs#L260-L331)。可借鉴有界复用、崩溃和释放的管理，不宜用 Office 依赖替代现有首张幻灯片、表格窗口和首段渐进预览。
- 若做高保真备选，按已安装/未安装 handler 分组，计入 `prevhost.exe` 开销；同测字体、可编辑草稿和只读边界。

**本机评估（2026-12-01）：保留内置渐进预览，不引入外部 COM。** 核对 32/64 位注册表的扩展名、ProgID、`PreviewHandlers` 和对应 CLSID：DOCX、XLSX、PPTX 均关联 WPS；没有发现 Microsoft Office 预览器。WPS 的三个类仅在 32 位视图注册，`LocalServer32` 均指向已安装的 `wps.exe /… /Preview`，且 `DisableLowILProcessIsolation=1`。这是[独立进程而非标准 prevhost 宿主](https://learn.microsoft.com/en-us/windows/win32/shell/preview-handlers#server-model-options)；仅计 `prevhost.exe` 会漏算 WPS，也不应为保真度放宽隔离。本次未激活 WPS，故无可比首屏耗时或内存数字。

- **已验证的只读边界。** 加密包（复合文件外壳或 ZIP 加密标志）不给正文和分页能力；仅限制修改、内容本身未加密的文档仍可只读预览。三入口都不从 Office 投影创建草稿或保存回原件。宿主可按[协议](host-protocol.md)提供渐进内容；未协商时仍用有界只读快照。
- **保真度与上限。** Word 首段保留文本，未知样式退回普通段落；Excel 只显示缓存值，缺少字体/样式不冒用其他样式；PPT 优先首张，使用本地字体，不能生成画面时保留可读文本。内置渐进表格最多 16 张，每窗口 32 行、64 列，每表最多 1,024 个窗口；幻灯片最多 150 张。超过显示范围标记为部分预览，不等同于源文件损坏。已读取的正文若发现 XML 或校验和错误则不发布；未选中的部分不承诺已验证。

### 归档与文件夹

- [QuickLook](https://github.com/QL-Win/QuickLook/blob/48f37a3/QuickLook.Plugin/QuickLook.Plugin.ArchiveViewer/ArchiveFile/ArchiveInfoPanel.xaml.cs#L75-L153) 与 [Peek](https://github.com/microsoft/PowerToys/blob/abe9f4e/src/modules/peek/Peek.FilePreviewer/Previewers/Archives/ArchivePreviewer.cs#L80-L187) 对压缩 tar 前向枚举、按项检查取消；Peek 也按扩展名缓存图标。
- **已验证：大归档按需分页与早停。** 文件夹先出首屏再索引；ZIP 仍须先完整验证中央目录，再显示前 500 项。大归档滚动到列表末段才请求下一批：完整目录在首次翻页时建立可取消的会话索引；前向读取的压缩 TAR 每次只读取到所需页及一个探测条目，关窗或换文件即早停。保持 50,000 条目录与 ZIP 中央目录 8 MiB 上限；跨卷或仅验证前缀的目录只列不解压，其他归档也只解压明确选中且已验证的成员。

### 音视频

- [Peek](https://github.com/microsoft/PowerToys/blob/abe9f4e/src/modules/peek/Peek.FilePreviewer/Previewers/MediaPreviewer/VideoPreviewer.cs#L103-L152) 先探测编码，再创建 MediaSource；[QuickLook](https://github.com/QL-Win/QuickLook/blob/48f37a3/QuickLook.Plugin/QuickLook.Plugin.VideoViewer/Plugin.cs#L55-L109) 用 MediaInfo 读尺寸和旋转。
- FlashPeek Media Foundation 路径已有 NV12/YUY2、单线程、样本次数和输出尺寸上限。已修复长 GOP 跳转取帧、暂停状态 seek 后画面不刷新及失败时临时文件残留。海报首屏、成功播放、第一次 seek 分开测；不能拿静态海报和完整播放器比速度。包含长 GOP、有旋转、无视频流和不支持编码时的退出。

## 架构：保留并完善现有边界

[QuickLook 的管道](https://github.com/QL-Win/QuickLook/blob/48f37a3/QuickLook/PipeServerManager.cs#L132-L165) 能撤掉仍在UI队列中的请求，并不等于能取消已进入编解码器的工作。[Peek](https://github.com/microsoft/PowerToys/blob/abe9f4e/src/modules/peek/peek/dllmain.cpp#L560-L649) 预先启动 UI 进程并根据前台事件唤醒，[在各阶段检查取消](https://github.com/microsoft/PowerToys/blob/abe9f4e/src/modules/peek/Peek.FilePreviewer/FilePreview.xaml.cs#L235-L301)，不能把它等同于 FlashPeek 可选的智能驻留。[Sushi](https://github.com/GNOME/sushi/blob/78425ca/src/core/main.js#L30-L40) 空闲约 12 秒退场，也有[过期任务清理和加载 watchdog](https://github.com/GNOME/sushi/blob/78425ca/src/core/mainWindow.js#L291-L369)。

FlashPeek 保留轻量监听、最近请求优先和前台资格判断。NSH 延后加载经 20 轮对照未采用；保留现有驻留策略，不为复制同行架构重写 IPC。

### Windows 快切生命周期回归

在 Windows 上使用 NSH 0.7.2、PowerShell 7、FFmpeg，以及 [benchmark 依赖](../scripts/benchmark/requirements.txt)。从仓库根目录运行，确保下面的三个输出目录尚不存在：

```powershell
New-Item -ItemType Directory -Force .validation-runtime
.\scripts\Build-Preview.ps1 -NshExe (Get-Command nsh).Source -OutputDir .validation-runtime\portable
python -B scripts/benchmark/fixtures.py .validation-runtime/fixtures
python -B scripts/benchmark/run_switch_lifecycle.py --package-dir .validation-runtime/portable/FlashPeek --fixture-dir .validation-runtime/fixtures --workspace .validation-runtime/lifecycle
```

已通过 20 文件快切回收回归，修复取消请求遗留临时目录的问题。默认先打开一份短文本，再以 50–150 ms 间隔投递 20 种格式；可加 `--cold`，并换一个新工作目录，直接从冷启动快切。脚本在不激活的独立桌面使用私有存储及 IPC，不启动全局监听器，也不会操作已安装版本。它走真实解码器与打包渲染器，但不模拟 Explorer 输入、不评估首绘像素，也不探查 NSH 内部线程。

`lifecycle.json` 区分已就绪与被覆盖的请求，记录被终止的解码进程及其退出耗时。最后一个 MP4 必须就绪并正常关闭；Windows Job Object 记录整个进程树在关闭后 0/1/3/15 秒的资源，15 秒时须无存活进程、无请求残留。空协议目录和固定路由锁不是临时产物。仅在失败后才由 Job Object 强制清场。

## 试验和合并门槛

1. **先固定基线与用例。** 每轮固定原始基线 SHA、比较 SHA、构建工具、依赖、Windows 版本、硬件/电源模式、DPI 和素材校验和。记录进程冷/暖、系统文件缓存冷/暖及入口，不跨机器混成一个数。若主分支变化，在最新主分支上再验证候选。
2. **先验证仪器。** 区分原生 worker 输出、窗口出现、真实内容首绘、可操作四个事件。窗口标题不能代替看见内容；同时采集进程树 private bytes 和 working set（后者共享页可能重复），记录临时文件和 0/1/3/15 秒后的回收。
3. **多版本、单变量、成对跑。** 至少 20 次交错或随机排序的 A/B；收益小或噪声大就增加轮数。记录全量用例的逐次数据、p50/p95、失败/超时/空白次数和量化波动；不截取最快的一批。复验方向一致后才声称有收益。
4. **全量守门。** 除目标性能或新功能外，所有已有格式、冷热和模式都列出差值，不允许错误、失焦或草稿丢失，不用清晰度或内容损失换速度。试验前为各指标设定绝对及相对的可接受波动；少数小退步单列，显著倒退或统计不确定则不合并。每个优化 PR 附运行命令、版本、原始数据与汇总。无人值守的无桌面 runner 只能证明它实际测到的子系统，不代替 Windows Explorer 首绘。
5. **重开实验的条件。** 上述四条未采用路径不再列为待办；仅在素材、实现或运行时发生实质变化时，用同一首绘与回收口径重新对照。
