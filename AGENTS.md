# 项目协作规则

## 性能优先

- 所有改动以降低常驻和峰值内存、缩短首屏与交互等待为原则。普通文件优先走轻量路径；大内容按需加载、按视口渲染，不为尚未点击的文件预开窗口。涉及性能取舍时用代表性场景验证，不以牺牲数据安全换取速度。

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

## 项目自治

- 主控代理作为本项目的第一责任人与推动者，拥有完整决策与推进权限，可自主规划并持续推进迭代、验收与发布，无需频繁请示或等待批准。
