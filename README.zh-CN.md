<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/icons/preview-dark.svg">
    <img src="assets/icons/preview-light.svg" alt="FlashPeek Logo" width="64" height="64">
  </picture>
</p>

<h1 align="center">FlashPeek</h1>

<p align="center">
  <strong>按下 <code>Space</code>，毫秒级预览任意 Windows 文件 —— 极低内存、全格式零依赖、支持实时编辑与安全保存。</strong>
</p>

<p align="center">
  <a href="https://github.com/MaxMiksa/flashpeek/releases/latest"><img alt="Latest Release" src="https://img.shields.io/github/v/release/MaxMiksa/flashpeek?label=Release&amp;color=2563eb&amp;logo=github&amp;logoColor=white" /></a>
  <img alt="Platform" src="https://img.shields.io/badge/Windows-10%20%7C%2011%20x64-0ea5e9" />
  <a href="LICENSE"><img alt="License" src="https://img.shields.io/badge/License-MIT-10b981" /></a>
  &nbsp;
  <a href="README.md"><img alt="English" src="https://img.shields.io/badge/English-1f2937" /></a>
</p>

<p align="center">
  在资源管理器或桌面选中文件/文件夹按 <strong>Space</strong> 即可预览，也支持终端命令行 <code>flashpeek &lt;路径&gt;</code>，或通过标准<a href="docs/host-protocol.md">宿主协议</a>接入任意外部应用。
</p>

<p align="center">
  <a href="assets/videos/flashpeek-promo.mp4">
    <img src="assets/videos/flashpeek-promo-poster.jpg" alt="观看 FlashPeek 66 秒产品宣传片" width="780" />
  </a>
  <br />
  <sub>▶ <a href="assets/videos/flashpeek-promo.mp4">观看 66 秒产品宣传片</a>（1080p · 20 fps · 9.0 MB）· 配乐："Chill Wave" by Kevin MacLeod (CC BY 4.0)</sub>
</p>

---

## 核心亮点

| 核心能力 | 为什么是 FlashPeek |
| :--- | :--- |
| **空格一键即启** | 在资源管理器或桌面选中任意文件/文件夹按 **`Space`** 即开；终端 CLI（`flashpeek`）与外部[宿主协议](docs/host-protocol.md)共享完全一致的预览、编辑与安全规则。 |
| **34 ms 极致速度** | 小文本热重开仅 **34 ms**，常见文件（文本 / 代码 / 长 Markdown / 12MP 大图 / PDF / 4K 视频）待机打开稳定在 **84–113 ms**（2026-12-06 实测）；本地持久化衍生缓存让重开提速 **6–13 倍**（零额外解码进程），6,000 文件大目录连切仅 **12.2 ms**，常驻 CLI 管道调用仅 **8.6 ms**。 |
| **8.3 MB 极低内存** | **智能 / 低内存模式**后台托盘仅占 **8.3 MB 工作集 / 1.5 MB 私有**，切回资源管理器时自动预热；即便默认**极速常驻模式**，在 NSH 0.8.1 下待机也仅 **28.1 MB 私有 / 61.8 MB 工作集**，且零缓存文件句柄占用。 |
| **全格式零依赖** | 原生内置 Markdown（离线数学公式与 Mermaid）、代码、表格、Office（`.docx`/`.xlsx`/`.pptx`）、PDF、SQLite、Jupyter Notebook、图片/RAW/SVG/字体、音视频、文件夹与压缩包 —— **无需安装 Office、WPS 或任何插件包**。 |
| **实时编辑与安全保存** | 按 **`Ctrl+E`** 或点击正文即可就地改完就走，不必另开编辑器；文档与配置支持语法校验**自动保存**，源码支持 **`Ctrl+S`** 手动保存，并内置磁盘外部修改冲突保护。 |

<p align="center">
  <img src="assets/screenshots/hero-markdown.png" alt="FlashPeek 渲染 Markdown 表格、Mermaid 流程图与数学公式" width="780" />
</p>

---

## 快速开始

### 一行命令安装（PowerShell）

```powershell
irm https://raw.githubusercontent.com/MaxMiksa/flashpeek/main/install.ps1 | iex
```

自动校验最新 GitHub Release 的 SHA-256 并静默安装到当前用户目录，配置 `flashpeek` 到 `PATH`（当前终端立即可用），同时开启全局 **Space** 预览与托盘监听。

<details>
<summary>CMD 一行命令与自定义安装选项</summary>

- **命令提示符（CMD）**：
  ```cmd
  powershell -NoProfile -ExecutionPolicy Bypass -Command "irm https://raw.githubusercontent.com/MaxMiksa/flashpeek/main/install.ps1 | iex"
  ```
- **自定义选项**（执行 `irm ... | iex` 前设置环境变量，或下载 `install.ps1` 后传参）：
  - `FLASHPEEK_VERSION` / `-Version` — 安装指定版本（如 `0.2.8`）
  - `FLASHPEEK_INSTALL_DIR` / `-InstallDir` — 自定义安装目录
  - `FLASHPEEK_NO_HOTKEY=1` / `-NoHotkey` — 不开启全局空格预览与开机自启
  - `FLASHPEEK_NO_PATH=1` / `-NoPath` — 不修改 `PATH`

</details>

### 手动下载

也可以前往 [**GitHub Releases**](https://github.com/MaxMiksa/flashpeek/releases/latest) 手动下载：

| 版本 | 适用场景 | 说明 |
| :--- | :--- | :--- |
| **安装包 (`FlashPeek-Setup.exe`)** | 日常 Windows 使用 *（推荐）* | 支持开机自启、自动将 `flashpeek` 加入 `PATH`、后台更新检查 |
| **便携版 (`FlashPeek.zip`)** | 免安装 / U 盘 / 手动管理 | 解压即用，更新需手动替换目录 |

### 三步上手

1. 运行 `FlashPeekHotkey.exe` 开启全局 **Space** 预览（系统托盘会出现轻量图标）。
2. 在文件资源管理器或桌面选中任意本地文件或文件夹，按下 **`Space`**。
3. 按 **`Esc`**（或非编辑状态下再按 **`Space`**）关闭；按 **`←` / `→`** 切换同目录相邻文件；按 **`Ctrl+E`** 切换 Markdown 编辑模式。

想保留当前页面作对照，可直接点击文件夹预览里的文件，或 Markdown 中指向文档所在目录及其子目录的本地文件链接。目标会在独立预览窗口打开；网页链接仍交给浏览器。

**手上只有路径？** 在聊天、终端或其他应用中复制一个本机文件或文件夹的完整路径，按 **`Ctrl+Alt+Shift+P`** 即可预览，不必切回资源管理器。支持资源管理器「复制文件地址」附带的双引号。快捷键被占用时，也可以右键托盘图标，选择「预览复制的路径」。FlashPeek 只在触发时读取剪贴板，不会修改其中的内容。

在资源管理器中多选本地文件后按 **`Space`**，从当前焦点文件开始，使用 **`←` / `→`** 或顶栏按钮按列表顺序循环预览已选文件。若方向键用于翻页或控制播放，可按 **`Alt+←` / `Alt+→`**；有未保存的修改时请先保存。

> 若空格与其他工具冲突，可在 FlashPeek 托盘菜单自定义预览快捷键（如 F8）、暂停或恢复监听，或重置为空格。文件对话框、搜索框和重命名输入框不会触发预览。

<details>
<summary>常用快捷键、托盘选项与更新说明</summary>

| 快捷键 | 功能 |
| :--- | :--- |
| `Space` / `Esc` | 打开或关闭预览窗口 |
| `←` / `→` 或 `Alt+←` / `Alt+→` | 多选时在已选项间循环，否则切换同目录相邻文件 |
| `Ctrl+E` | 切换 Markdown 预览 / 编辑模式 |
| `Ctrl+F` | 页内搜索（文本、Markdown、Office、文件夹、压缩包） |
| `Alt+Enter` | 进入 / 退出全屏（也可点击关闭按钮旁的全屏图标） |
| `Ctrl+` `+` / `-` / `0` | 放大 / 缩小 / 重置内容，窗口大小不变 |
| `Ctrl+Shift+O` | 用默认程序打开或在资源管理器中定位原文件 |
| `Ctrl+Shift+T` | 置顶窗口（置顶期间新预览将在独立窗口打开，方便并排对比） |
| `Ctrl+Shift+H` | 固定或自动隐藏顶部栏 |
| `Ctrl+C` | 复制当前图片或视频当前帧（PDF 页面文本复制为 `Ctrl+Shift+C`） |

- **托盘菜单**：可切换极速常驻 / 低内存 / 智能模式，设置开机自启、字体预览、检查更新（安装版）或退出。智能模式在资源管理器连续离开前台 5 秒后恢复低内存策略，不会关闭正在使用的预览。也支持在 PowerShell 中执行 `FlashPeekHotkey.exe --enable | --disable | --status | --stop`。
- **更新方式**：安装版支持后台检测更新，并通过 `FlashPeekUpdater.exe --check` / `--update` 校验 SHA-256 后自动升级；便携版先执行 `FlashPeekHotkey.exe --stop` 再覆盖文件夹即可。

</details>

---

## 支持格式

| 类别 | 内置能力 |
| :--- | :--- |
| **Markdown、表格与代码** | 渲染 Markdown（离线 LaTeX 公式、Mermaid 图表、可折叠大纲）、CSV/TSV 对齐表格、UTF-8 / UTF-16 / GBK / GB18030 纯文本（超过 160 KiB 自动 Head/Tail 分块分页）、源码语法高亮 |
| **Office 文档（只读）** | 零 Office/WPS 依赖原生解析 `.docx`、`.xlsx`（多工作表、样式与合并单元格）、`.pptx`（幻灯片大纲）；对旧版 `.doc` / `.xls` / `.ppt` 提供轻量文本提取 |
| **SQLite（只读）** | 浏览 `.sqlite`、`.sqlite3` 和 SQLite `.db` 的数据表；每表最多预览 200 行、16 列，BLOB 仅显示大小 |
| **Jupyter Notebook（只读）** | 浏览 `.ipynb` v4 的 Markdown、代码和已保存的输出，不执行单元格 |
| **PDF** | 多页按需渲染、缩放、页码跳转、可折叠缩略图侧边栏与按页提取可选文本 |
| **图片、矢量图与字体** | JPEG（最高 50 MP）、PNG、WebP、BMP、GIF、ICO、TIFF、SVG、WIC 支持的 HEIC/AVIF 及相机 RAW 缩略图，支持缩放、拖拽平移、90° 旋转与 `Ctrl+C` 复制；支持在托盘按需开启 `.ttf` / `.otf` 字体预览 |
| **音频与视频** | 本地播放（支持按需流式读取）MP3、WAV、M4A、FLAC、OGG、AAC、WMA 与 MP4、M4V、MOV、WebM、MKV，支持 **50.6 ms / 97.9 ms**（360p / 4K）逐帧步进（`,` / `.`）、零回跳恢复播放、复制当前帧、进度条与音量调节 |
| **文件夹与压缩包（只读）** | 文件夹广度优先分页概览；原生浏览 `.zip`（兼容 Windows OEM/GBK 与 UTF-8 文件名）、`.rar`、`.7z`、`.tar`/`.gz`/`.bz2`/`.xz` 目录，并支持免解压直接预览单个内部文件与一层嵌套压缩包 |

遇到不支持、仅云端占位、被占用或超出体积限制的文件时，FlashPeek 会展示简洁的状态卡片说明原因，并提供一键 **打开** 与 **定位** 操作。

SQLite 预览使用 Windows 内置引擎。若数据库仍依赖日志或 WAL 辅助文件，请关闭写入应用并完成检查点，或导出独立副本；FlashPeek 不会恢复或修改数据库。

**Jupyter Notebook（`.ipynb`，v4）** 以只读方式打开，可查看 Markdown、带语言和执行计数的代码，以及已保存的文本、流、PNG/JPEG 图片和错误摘要。不启动内核，不加载 HTML、脚本或外部图片。文件上限为 4 MiB，最多显示前 200 个单元格；截断或省略内容时会提示。

<p align="center">
  <img src="assets/screenshots/preview-office.png" alt="零依赖多工作表 Excel 预览" width="760" />
</p>

<p align="center">
  <img src="assets/screenshots/preview-archive.png" alt="内置 ZIP 压缩包目录预览" width="760" />
</p>

---

## 预览即编辑与安全保护

所有入口均支持直接编辑 160 KiB 以内的可写 UTF-8 文本文件（除非传入 `--read-only`）。资源管理器和 CLI 会在源文件变动时自动重载无修改的预览（包括只读预览）；外部宿主可按协议启用变动通知。若编辑期间文件在磁盘上被外部修改，FlashPeek 会保留你的草稿并提示复制或重新加载，绝不静默覆盖。

- **Markdown 阅读位置** — 在预览和编辑之间切换时，继续显示当前段落附近的内容，不必重新滚动查找。
- **自动保存** — Markdown、纯文本、笔记、CSV/TSV 及结构化配置文件（`.json`、`.yaml`、`.toml`、`.ini` 等）；配置文件语法有误时不会写入磁盘。
- **仅 `Ctrl+S` 保存** — 常见源码文件（`.ts`、`.js`、`.py`、`.rs`、`.go`、`.cs`、`.cpp`、`.ps1` 等）；关闭窗口绝不会替你自动保存未提交的草稿。
- **只读保护** — 二进制 / Office / 压缩包、非 UTF-8 编码、真实 `.env` 文件、截断的大文件视图、混合换行符以及硬链接 / 重定向文件会以只读模式打开并清晰提示原因。

<p align="center">
  <img src="assets/screenshots/preview-code.png" alt="TypeScript 源码语法高亮预览" width="760" />
</p>

<details>
<summary>查看完整可编辑扩展名规则</summary>

- **自动保存**：`.md`、`.markdown`、`.txt`、`.text`、`.rst`、`.adoc`、`.org`、`.log`、`.csv`、`.tsv`、`README`、`LICENSE`、`.json`、`.jsonc`、`.yaml`、`.yml`、`.toml`、`.ini`、`.gitignore`、`.gitattributes`、`.env.example`。
- **仅 `Ctrl+S` 保存**：`.js`、`.ts`、`.tsx`、`.jsx`、`.py`、`.sh`、`.ps1`、`.html`、`.css`、`.scss`、`.less`、`.xml`、`.sql`、`.rs`、`.go`、`.java`、`.cs`、`.cpp`、`.c`、`.h`、`.hpp`、`.bat`、`.cmd`、`.vue`、`.svelte`、`Dockerfile`、`Makefile`。

详细保存安全机制与内存实测见 [docs/text-autosave.md](docs/text-autosave.md)。

</details>

---

## 性能与竞品对比

在同一台 Windows 11 机器上与 QuickLook 4.5.0、PowerToys Peek 0.97.2、WinQuickLook 3.11.11 实测对比：

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/charts/benchmark-comparison-dark.svg">
    <source media="(prefers-color-scheme: light)" srcset="assets/charts/benchmark-comparison-light.svg">
    <img src="assets/charts/benchmark-comparison-light.svg" alt="Windows 11 性能对比：FlashPeek vs QuickLook vs PowerToys Peek vs WinQuickLook" width="100%">
  </picture>
</p>

| 指标 / 能力 | FlashPeek v0.2.8 | QuickLook 4.5.0 | PowerToys Peek 0.97.2 | WinQuickLook 3.11.11 |
| :--- | :--- | :--- | :--- | :--- |
| **空闲内存** | **28.1 MB 私有 / 61.8 MB 工作集** *（低内存 / 智能：**8.3 MB 工作集 / 1.5 MB 私有**）* | 115.9 MB | 104.7 MB（+ 宿主） | 129.8 MB |
| **小文本打开** | **34 ms** *（热重开）* / **85 ms** *（待机打开）* | 475 ms | 876 ms | —* |
| **1,400 行 TS 打开 / 内存** | **113 ms / 119 MB** *（92 MB 私有）* | 471 ms / 428 MB | 851 ms / 572 MB | 88 ms / 212 MB |
| **长 Markdown 打开 / 内存** | **84 ms / 118 MB** *（100 MB 私有）* | 496 ms / 690 MB | 853 ms / 413 MB | 85 ms / 415 MB |
| **12MP PNG 打开 / 内存** | **85 ms / 111 MB** *（106 MB 私有）* | 453 ms / 517 MB | 850 ms / 308 MB | 132 ms / 477 MB |
| **32 MiB 日志打开 / 内存** | **112 ms / 109 MB** *（Head/Tail 分块）* | 880 ms / 504 MB | 849 ms / 848 MB | 564 ms / 497 MB |
| **PDF 首页渲染** | **111 ms** *（108 MB 工作集）* | 648 ms | 853 ms | —* |
| **4K 视频打开 / 内存** | **113 ms / 221 MB** | 546 ms / 1,202 MB | 876 ms / 516 MB | 113 ms / 686 MB |
| **直接编辑与保存** | **支持** *（自动保存 + `Ctrl+S`）* | 不支持 | 不支持 | 不支持 |
| **Office 与压缩包** | **内置零依赖** | 依赖插件 / 系统组件 | 依赖系统组件 / 无 | 依赖系统组件 / 无 |
| **触发入口** | 资源管理器、CLI、宿主协议 | 资源管理器 + 第三方管理器 | 资源管理器（`Ctrl/Shift+Space`） | 资源管理器 |

> **2026-12-06 专项优化实测**：持久化衍生缓存命中后，12MP PNG / PDF / 4K 封面后端准备提速 **7.6–13.4 倍**（零额外解码进程）；6,000 文件大目录切换首跳 **34.9 ms**、连续 **12.2 ms**；常驻 CLI 管道提交 **8.6 ms**（30/30 成功）；视频逐帧步进延迟降幅 **71–74%**（360p 50.6 ms / 4K 97.9 ms）。

<sub>FlashPeek v0.2.8 数值为 NSH 0.8.1 下开启默认持久化衍生缓存的 3 轮中位数，内存列统一为峰值工作集（WS），与上方 SVG 对比图一致。*WinQuickLook 基于未打包源码构建测试，部分格式在渲染前因文件关联图标错误未弹出窗口。完整功能对比、测试口径与原始数据见 <a href="docs/benchmarks/windows-2026-12-06-perf-optimization.md">2026-12-06 性能优化实测</a>、<a href="docs/benchmarks/windows-2026-12-05-nsh-0.8.1.md">NSH 0.8.1 升级实测</a>、<a href="docs/benchmarks/windows-2026-12-05-video-session.md">视频会话复用实测</a>、<a href="docs/competitor-comparison.md">竞品详细对比</a>、<a href="docs/preview-performance.md">性能与加载策略</a> 与 <a href="docs/windows-preview-benchmark.md">Windows 基准测试</a>。</sub>

---

## 命令行与外部应用集成

将 FlashPeek 目录加入 `PATH` 后，可在 PowerShell、CMD、脚本或 AI 助手中直接调用：

```powershell
flashpeek README.md                  # 预览文件（支持类型可直接编辑）
flashpeek .\docs --read-only         # 强制只读预览
flashpeek .\report.pdf --wait        # 等待预览窗口关闭后返回
flashpeek .\a.png --new-window       # 在新窗口打开以便并排对比
flashpeek --close                    # 关闭当前活动预览窗口
```

常用参数：`--read-only` · `--new-window` · `--wait` · `--lang <zh|en>` · `--close` · `--help` · `--version`

任何第三方桌面应用均可通过 CLI 或标准 [**宿主协议**](docs/host-protocol.md) 直接接入 FlashPeek，无需运行 `FlashPeekHotkey.exe`。

---

## 本地构建与开源协议

本地构建仅需 [NSH 0.8.1 (Windows x64)](https://github.com/longbridge/nsh/releases/tag/v0.8.1) 与 Visual Studio C++ x64 生成工具（标准构建无需本地 Rust 环境）。完整构建、测试与数据集生成步骤见 [**docs/development.md**](docs/development.md)。

FlashPeek 源码采用 [MIT 协议](LICENSE)开源。发行包中附带 NSH 预构建运行器（Apache-2.0）与[内置配置解析器](docs/CONFIG-PARSER-LICENSES.txt)的开源许可声明。

<!-- Global view counter -->
<img src="https://komarev.com/ghpvc/?username=MaxMiksa&color=ffa657&style=flat-square&label=VIEWS" width="1" height="1" alt="" />
