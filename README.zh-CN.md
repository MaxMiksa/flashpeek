<p align="center">
  <img src="assets/banners/flashpeek-hero.png" alt="FlashPeek — 按下 Space，快速预览 Windows 文件" width="100%" />
</p>

<p align="center">
  <a href="https://github.com/MaxMiksa/flashpeek/releases/latest"><img alt="Latest Release" src="https://img.shields.io/github/v/release/MaxMiksa/flashpeek?label=Release&amp;color=2563eb&amp;logo=github&amp;logoColor=white" /></a>
  <img alt="Platform" src="https://img.shields.io/badge/Windows-10%20%7C%2011%20x64-0ea5e9" />
  <a href="LICENSE"><img alt="License" src="https://img.shields.io/badge/License-MIT-10b981" /></a>
  &nbsp;
  <a href="README.md"><img alt="English" src="https://img.shields.io/badge/English-1f2937" /></a>
</p>

<p align="center">
  <strong>按下 <code>Space</code>，快速预览 Windows 文件 —— 低内存待机，无需安装 Office，支持就地编辑文本。</strong>
  <br />
  在资源管理器或桌面选中文件/文件夹按 <strong>Space</strong> 即可预览，也支持终端命令行 <code>flashpeek &lt;路径&gt;</code>，或通过标准<a href="docs/host-protocol.md">宿主协议</a>接入任意外部应用。
</p>

---

https://github.com/user-attachments/assets/517e9235-564e-4878-a099-95667c4eca1e

<p align="center">
  <sub>▶ 66 秒产品宣传片（1080p · 24 fps）· 配乐："Chill Wave" by Kevin MacLeod (CC BY 4.0)</sub>
</p>

---

## 核心亮点

| 核心能力 | 为什么是 FlashPeek |
| :--- | :--- |
| **空格预览** | 在资源管理器或桌面按 `Space`，也可用命令行打开本地路径。外部应用可通过[宿主协议](docs/host-protocol.md)展示只读快照。 |
| **[智能模式](#性能与竞品对比)** | 冷待机时只保留托盘监听。资源管理器切到前台时，FlashPeek 会提前加载预览组件。 |
| **内置常用格式** | 原生预览 Markdown、代码、Office、PDF、SQLite、Notebook、图片、音视频及压缩包目录，无需安装 Office 或 WPS。 |
| **就地编辑** | 按 `Ctrl+E` 编辑支持的可写文本。普通文本和常见源码会自动保存，配置文件通常需按 `Ctrl+S`。只想查看时用 `--read-only`。 |

<p align="center">
  <img src="assets/screenshots/hero-markdown.svg" alt="FlashPeek 渲染 Markdown 表格、Mermaid 流程图与数学公式" width="780" />
</p>

---

## 快速开始

从 [GitHub Releases](https://github.com/MaxMiksa/flashpeek/releases/latest) 下载 [**FlashPeek.zip**](https://github.com/MaxMiksa/flashpeek/releases/latest/download/FlashPeek.zip)，完整解压到一个新文件夹。**开启空格预览时，请根据解压后的文件选择启动程序：**

| 解压后看到的文件 | 双击运行 |
| :--- | :--- |
| 有 `FlashPeekWorker.exe`（原生版，如 v0.4.0） | **`FlashPeek.exe`**，让 `FlashPeekWorker.exe` 留在同一目录，无需单独启动 |
| 有 `FlashPeekHotkey.exe`（v0.2.6） | **`FlashPeekHotkey.exe`**，不是同目录的 `FlashPeek.exe` |

[PowerShell 安装脚本](install.ps1) 仅适用于提供 `FlashPeek-Setup.exe` 的版本。下文介绍**原生版 v0.4.0**，旧版快捷键和保存规则可能不同。

### 三步上手

1. 按上表启动对应程序。看到系统托盘图标即表示程序已常驻，不会弹出主窗口。
2. 在文件资源管理器或桌面选中任意本地文件或文件夹，按下 **`Space`**。
3. 按 **`Esc`** 关闭，按 **`Alt+←` / `Alt+→`** 切换相邻文件。音视频预览中，`Space` 用于播放或暂停。

**浏览文件夹**：双击条目或选中后按 `Enter`，在同一窗口进入。阅读时按 `Backspace` 或 `Esc` 返回上一级。要并排对照，可用 `flashpeek --new-window <路径>`。

**预览剪贴板**：按 **`Ctrl+Alt+V`**、选择托盘菜单「预览剪贴板」或运行 `flashpeek --clipboard`。如果复制的是资源管理器中的文件，触发预览时会打开第一项；如果是图片或纯文本，则只读显示。用「复制文件地址」得到的路径是文本，要打开对应文件请把路径传给命令行。

在资源管理器中多选本地文件后按 **`Space`**，从当前焦点文件开始，使用 **`←` / `→`** 或顶栏按钮按列表顺序循环预览已选文件。若方向键用于翻页或控制播放，可按 **`Alt+←` / `Alt+→`**；有未保存的修改时请先保存。

<details>
<summary>常用快捷键、托盘选项与更新说明</summary>

| 快捷键 | 功能 |
| :--- | :--- |
| `Space` / `Esc` | 阅读时关闭或返回上一级；编辑时空格输入字符，播放时空格控制播放 |
| `←` / `→` 或 `Alt+←` / `Alt+→` | 切换文件；PDF 中用左右键翻页，按住 `Alt` 切换文件 |
| `Ctrl+E` / `Ctrl+S` | 切换文本编辑或 Markdown 源码、保存；SVG 只能切换查看源码 |
| `Ctrl+F` | 搜索文本或 PDF；Markdown 和 SVG 会切到源码视图 |
| `Alt+Enter` | 进入或退出全屏 |
| `Ctrl+加号` / `Ctrl+减号` / `Ctrl+0` | 放大、缩小或重置内容，窗口大小不变 |
| `Ctrl+Shift+T` | 切换窗口置顶 |
| `Ctrl+C` | 复制图片、视频当前帧或 PDF 文本 |
| `R` / `L` · `I` | 顺时针 / 逆时针旋转图片、查看图片信息 |

- **托盘菜单**：切换智能、极速常驻或低内存模式，检查更新或退出。
- **便携版更新**：先保存修改、关闭预览并从托盘退出，再将新 ZIP 解压到新目录。不要与旧版混用，也不要同时运行两个托盘程序。

</details>

---

## 支持格式

**HTML 网页（v0.3.1 起）**：选中本地固定磁盘上的 `.html` 或 `.htm` 按空格、在文件夹预览中打开，或用普通命令行打开，都会交给默认浏览器。打开时只请求一次前台焦点，不持续置顶。浏览器决定是否复用已有窗口，页面脚本可能运行，修改后需在浏览器刷新。调用失败时回退到源码。查看不可信文件的源码请用 `FlashPeek.exe --wait --read-only 文件.html`（单用 `--read-only` 仍可能启动浏览器）；外部宿主提供的文本也只显示源码。

| 类别 | 内置能力 |
| :--- | :--- |
| **Markdown、表格与代码** | 渲染 Markdown（离线 LaTeX 公式、Mermaid 图表、可折叠大纲）、CSV/TSV 对齐表格、UTF-8 / 带 BOM 的 UTF-16 / GBK 纯文本（超过 160 KiB 自动 Head/Tail 分块分页）、源码语法高亮 |
| **Office 文档（只读）** | 零 Office/WPS 依赖原生解析 `.docx`、`.xlsx`（多工作表、样式与合并单元格）、`.pptx`（幻灯片大纲）；对旧版 `.doc` / `.xls` / `.ppt` 提供轻量文本提取 |
| **SQLite（只读）** | 浏览 `.sqlite`、`.sqlite3` 和 SQLite `.db` 的数据表；每表最多预览 200 行、16 列，BLOB 仅显示大小 |
| **Jupyter Notebook（只读）** | 浏览 `.ipynb` v4 的 Markdown、代码和已保存的输出，不执行单元格 |
| **电子书与开放文档（只读）** | 提取 EPUB 中的 XHTML 正文和 ODT、ODS、ODP 的文本与表格，不还原原始版式 |
| **PDF** | 多页按需渲染、缩放、页码跳转、可折叠缩略图侧边栏与按页提取可选文本 |
| **Graphviz（只读）** | `.dot` / `.gv` 显示源码；支持的简单图还显示节点数与边数，不生成布局图 |
| **图片、矢量图与字体** | JPEG、PNG、WebP、BMP、GIF、ICO、TIFF、SVG、RGB 或灰度 PSD 合成图、系统解码器支持的 HEIC/AVIF、部分相机 RAW 内嵌预览；支持 `.ttf` / `.otf` 字体预览 |
| **音频与视频** | MP3、WAV、M4A、FLAC、OGG、AAC、WMA、MP4、M4V、MOV、WebM、MKV、AVI、WMV 等，播放取决于系统解码器。支持进度、音量、视频逐帧步进（`,` / `.`）和复制当前帧 |
| **文件夹与压缩包（只读）** | 文件夹概览与逐级浏览；查看 ZIP、RAR、7z、TAR、TGZ、ISO 等目录或 GZ、BZ2、XZ 等压缩文件信息。当前不直接打开包内文件 |

不支持、仅云端占位、无法读取或超出限制的文件会显示状态提示。可用时，可从顶栏打开原文件或在资源管理器中定位。

SQLite 预览使用 Windows 内置引擎。若数据库仍依赖日志或 WAL 辅助文件，请关闭写入应用并完成检查点，或导出独立副本；FlashPeek 不会恢复或修改数据库。

**Jupyter Notebook（`.ipynb`，v4）** 以只读方式打开，可查看 Markdown、带语言和执行计数的代码，以及已保存的纯文本、输出流和错误摘要。不启动内核，不加载 HTML、脚本或图片输出。文件上限为 4 MiB，最多显示前 200 个单元格；截断或省略内容时会提示。

---

## 预览即编辑与安全保护

**只想查看、不想修改原文件？** 请用 `flashpeek --read-only <路径>`。对可编辑的本地文件，按 `Ctrl+E` 进入编辑；`Ctrl+S` 可立即保存。外部宿主的 `.previewreq` 快照始终只读。

- **自动保存**：Markdown、纯文本、日志和常见源码（如 `.ts`、`.py`、`.cpp`、`.ps1`）在停止输入约 450 毫秒后尝试写回，不必等到关闭窗口。
- **手动保存**：JSON、YAML、TOML、INI、XML、`.env`、`.gitignore` 等需按 `Ctrl+S`。保存前请自行检查语法，FlashPeek 不验证配置是否有效。
- **编码与大小**：只编辑可完整载入的文本，原文件和保存结果均不能超过 160 KiB。保存使用 UTF-8，非 UTF-8 文本可能转码，混合换行可能被统一。要保留原编码或混合换行，请用只读模式。
- **冲突与草稿**：本地文件变化时，无修改的预览会尝试重载；有草稿时暂停自动保存，可先复制草稿再重载。未保存的修改会阻止关闭或切换文件。

<p align="center">
  <img src="assets/screenshots/preview-code.svg" alt="TypeScript 源码语法高亮预览" width="760" />
</p>

[查看手动保存清单、只读限制与保存失败处理](docs/text-autosave.md#中文)。

---

## 性能与竞品对比

Preview v1.1 · 同一台 Windows 11 电脑，100 Hz，每个文件测 3 轮。FlashPeek 使用智能模式：后台工作集在冷待机时测量，打开文件则在资源管理器切到前台、预热完成后测量。

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/charts/benchmark-comparison-dark.svg">
    <source media="(prefers-color-scheme: light)" srcset="assets/charts/benchmark-comparison-light.svg">
    <img src="assets/charts/benchmark-comparison-light.svg" alt="FlashPeek（智能模式）、WinQuickLook、QuickLook 和 PowerToys Peek 的冷待机内存及 TS、日志、PNG、4K MP4 的预览耗时与私有内存" width="100%">
  </picture>
</p>

精简图展示四款应用都有可比读数的四个样本。4K MP4 计时到首个非空预览画面，不代表开始播放。百分比表示 FlashPeek 相比其余三款中的最低中位数减少了多少。

<details>
<summary><strong>查看全部 12 个样本的图表与逐项数据</strong></summary>

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/charts/benchmark-details-dark.svg">
    <source media="(prefers-color-scheme: light)" srcset="assets/charts/benchmark-details-light.svg">
    <img src="assets/charts/benchmark-details-light.svg" alt="四款工具的冷待机内存、12 个样本的打开耗时及私有内存" width="100%">
  </picture>
</p>

文件行显示**正文上屏耗时 / 按键后 500 ms 的私有内存**。计时从按下空格开始，到正文与各自参考画面的匹配度持续达到 90%。4K 视频只计首个非空预览画面，不代表开始播放。

<!-- preview-v1:start -->
| 测试项目 | FlashPeek（智能模式） | WinQuickLook | QuickLook | PowerToys Peek |
| :--- | ---: | ---: | ---: | ---: |
| 待机工作集 | **0.2 MiB** | 107.7 MiB | 113.5 MiB | 159.2 MiB |
| 待机私有内存 | **1.8 MiB** | 81.1 MiB | 85.9 MiB | 85.1 MiB |
| 小文本 | **23.6 ms / 4.2 MiB** | 未弹窗 | 367.4 ms / 341.4 MiB | 399.1 ms / 1289.1 MiB |
| 1,400 行 TS | **23.3 ms / 4.4 MiB** | 79.0 ms / 631.9 MiB | 378.5 ms / 324.9 MiB | 611.5 ms / 476.9 MiB |
| 长 Markdown | **26.3 ms / 5.2 MiB** | 198.8 ms（源文） / 457.8 MiB | 763.9 ms / 323.0 MiB | 271.3 ms / 1634.7 MiB |
| 32 MiB 日志 | **24.9 ms / 4.8 MiB** | 756.7 ms / 458.6 MiB | 762.3 ms / 307.0 MiB | 9953.6 ms / 556.5 MiB |
| 大型 CSV | **27.4 ms / 4.9 MiB** | 未弹窗 | 406.9 ms / 285.1 MiB | 655.5 ms / 2671.3 MiB |
| 12 MP PNG | **58.3 ms / 10.4 MiB** | 138.6 ms / 591.1 MiB | 380.0 ms / 453.5 MiB | 184.4 ms / 470.5 MiB |
| 24 MP JPEG | **116.7 ms / 9.4 MiB** | 未弹窗 | 413.8 ms / 611.1 MiB | 261.6 ms / 775.9 MiB |
| PDF | **152.3 ms / 4.5 MiB** | 未弹窗 | 869.5 ms / 381.5 MiB | 1168.3 ms / 494.4 MiB |
| 大型 DOCX | **29.2 ms / 4.5 MiB** | 未弹窗 | 仅属性卡 | 3234.2 ms / 350.9 MiB |
| 大型 XLSX | **33.7 ms / 4.4 MiB** | 未弹窗 | 仅属性卡 | 仅 1 次有效 |
| TAR.GZ | **36.4 ms / 4.4 MiB** | 仅属性卡 | 456.0 ms / 403.4 MiB | 671.9 ms / 565.2 MiB |
| 4K MP4（预览首帧） | **19.5 ms / 4.7 MiB** | 74.9 ms / 884.5 MiB | 134.2 ms / 973.7 MiB | 478.0 ms / 472.3 MiB |
<!-- preview-v1:end -->

补测时按文件将超时上限延长到 8–19 秒。每项至少两次有效才报告中位数；未弹窗和仅显示属性卡不算成功预览。WinQuickLook 的 Markdown 源文耗时单独标注。Peek 的预览界面在测试期间曾重启，内存包含 PowerToys 宿主。

[测量方法](docs/unified-preview-v1.md) · [完整读数](docs/benchmarks/preview-v1/current.csv) · [逐次补测记录](docs/benchmarks/preview-v1/recheck-trials.csv)

</details>

---

## 命令行与外部应用集成

将 FlashPeek 目录加入 `PATH` 后，可在 PowerShell、CMD、脚本或 AI 助手中直接调用：

```powershell
flashpeek README.md                  # 预览文件（支持类型可直接编辑）
flashpeek .\docs --read-only         # 强制只读预览
flashpeek .\report.pdf --wait        # 等待预览窗口关闭后返回
flashpeek .\a.png --new-window       # 在新窗口打开以便并排对比
flashpeek --clipboard                # 预览剪贴板内容
flashpeek --close                    # 请求关闭预览（优先托盘实例）
```

常用参数：`--read-only` · `--new-window` · `--wait` · `--clipboard` · `--resident` · `--close` · `--help`

外部应用可以通过 CLI 传入已授权的本地路径；如果不应让预览器访问原文件，请通过[宿主协议](docs/host-protocol.md)提交只读快照。

---

## 本地构建与开源协议

本地构建需要 Visual Studio C++20 x64 生成工具和 Windows SDK（零 Node.js / Rust / .NET 外部依赖）。执行 `.\scripts\Build-Native.ps1 -OutputDir dist\release -PackageZip` 即可完成编译并生成 `dist\release\FlashPeek-Native.zip`。详情见 [**docs/development.md**](docs/development.md)。

FlashPeek 源码采用 [MIT 协议](LICENSE)开源。

## 文档与社区

[文档导航](docs/README.md) · [命令行](docs/cli.md) · [隐私说明](docs/privacy.md) · [常见问题](docs/troubleshooting.md) · [获取帮助](SUPPORT.md)

[参与贡献](CONTRIBUTING.md) · [产品路线图](docs/roadmap.md) · [版本记录](CHANGELOG.md) · [安全漏洞私密报告](SECURITY.md) · [第三方声明](THIRD-PARTY-NOTICES.md)

<!-- Global view counter -->
<img src="https://komarev.com/ghpvc/?username=MaxMiksa&color=ffa657&style=flat-square&label=VIEWS" width="1" height="1" alt="" />
