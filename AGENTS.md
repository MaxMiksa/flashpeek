# 项目协作规则

## 性能优先

- 所有改动以降低常驻和峰值内存、缩短首屏与交互等待为原则。普通文件优先走轻量路径；大内容按需加载、按视口渲染，不为尚未点击的文件预开窗口。涉及性能取舍时用代表性场景验证，不以牺牲数据安全换取速度。
- **对外展示与竞品对比统一使用 Smart 模式口径**：后台空闲内存直接对应冷态（低内存待机，仅原生托盘监听），文件打开速度直接对应热态（资源管理器前台预热后的热打开）。README、对比图表、竞品对比文档默认一律按此映射呈现，不得以未预热的 `idle-open` 延迟或全时常驻内存替代主口径。

## 独立纯净边界

- **FlashPeek** 是 100% 独立的 Windows 全面预览产品。仓库内不得引入或保留任何特定外部宿主的品牌名称、专属业务逻辑或私有桥接层。
- 外部应用统一通过标准通用宿主协议（`docs/host-protocol.md`）或命令行 CLI 接入，由外部应用在其自身仓库中维护适配层。

## 跨入口体验一致

- FlashPeek 是同一项服务。对于同一个文件，从 Windows 资源管理器/桌面（全局空格）、命令行 CLI 或外部通用宿主协议打开时，应提供一致的核心能力和交互：支持哪些文件、能否编辑、如何保存，以及如何处理未保存修改、保存失败和外部修改冲突。
- 新增或修改核心能力时，同步考虑各入口并优先复用规则。若因系统能力、权限或安全边界必须保留差异，不放宽保护来换取一致，应明确说明受限原因与替代操作。

## 改动域与最小必跑验收

按实际改动范围分层验收，避免小改动盲目跑全量构建：

| 改动域 | 最小必跑验收 |
| :--- | :--- |
| 前端逻辑 / UI（`app/`） | 先跑对应单测 `node --test app/<file>.test.mjs`，通过后跑 `node --test app/*.test.mjs` 与 `nsh test .` |
| 原生热键 / 启动器（`windows/hotkey/`、`windows/launch/`） | `.\scripts\Test-Preview.ps1 -NativeOnly` |
| C# 后端 / 协议 / 更新器（`windows/*.cs`、`updater/`） | `.\scripts\Test-Preview.ps1 -NshExe <path>`（仅做回归时可加 `-ProductRegressionsOnly`） |
| 窗口弹出 / 复用 / 隐藏 / 关闭 / 焦点 | 必须按 [窗口焦点验收](docs/development.md#window-focus-acceptance) 在真实 Windows 桌面检查键盘去向（运行 `python scripts/test-nested-window-focus.py <packaged FlashPeek.exe>`），不以“看得到窗口”、置顶或无头测试替代 |
| 性能敏感改动（解码 / 解析 / 驻留 / 延迟） | 按 [性能基准触发规则](scripts/benchmark/AGENTS.md) 决定是否手动触发对应档位 Benchmark |
| 纯文档 / 静态展示资源 | 免跑代码测试与打包构建 |

## 部署与拉起

- 正式版安装目录为 `D:\Apps\FlashPeek`。
- `FlashPeek.exe` 为瞬时启动器，执行后会退出；拉起并校验存活时，应直接指定常驻进程 `FlashPeekHotkey.exe`。

## 宣传视频交付规范

- 渲染管线保持 **4K（3840×2160）超采样渲染 → 1080p 输出**，禁止为压缩体积直接降低渲染分辨率到 720p 及以下。
- Web / README 交付版（[flashpeek-promo.mp4](assets/videos/flashpeek-promo.mp4)）统一由 `FlashPeek-Promo-Lab` 原始 RGB 帧直出 **1080p · 24 fps · 2-pass `libx264`**（目标体积约 **8 MB**，视频码率 `910k`、`preset slow`、`g=120`、`deblock=-2,-2:aq-mode=2:bframes=4:ref=5`，音频 `AAC 96k`），禁止先出有损母版再二次转码或叠加 CAS 锐化。
- 生成命令：`python studio/film_v12.py --light --web`。

## 项目自治

- 主控代理作为本项目的第一责任人与推动者，拥有完整决策与推进权限，可自主规划并持续推进迭代、验收与发布，无需频繁请示或等待批准。
