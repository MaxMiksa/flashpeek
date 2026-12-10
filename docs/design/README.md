# FlashPeek 设计参考与 Design Tokens

本目录存放已批准的界面视觉参考效果图，与单一真源样式配置 [design-tokens.json](../../native/theme/design-tokens.json) 配套使用。

## 当前主视觉参考（Native-v9 · 纯灰黑白 + Noto Sans SC）

| 文件 | 适用场景 | 核心设计规范 |
| :--- | :--- | :--- |
| [v9-mono-audio-status.png](mockups/v9-mono-audio-status.png) | 音频/视频播放页 & 状态提示页 | 纯灰黑白无蓝配色、实色顶栏（仅真实取景框眼睛 Logo，无多余顶线）、去框化全宽音视频控件、去框且无重复按钮的状态提示页 |
| [v9-mono-code-table.png](mockups/v9-mono-code-table.png) | 代码/文本页 & 可排序表格页 | 实色顶栏统一收编编辑按钮（取消底部编辑栏）、行列数并入顶栏文件大小之后、列头点击排序指示箭头、纯灰黑白选中态 |

## 历史参考（Native-v7/v8）

- [v7-light-markdown.png](mockups/v7-light-markdown.png)（浅色 Markdown 大纲与正文排版结构参考）
- [v7-dark-media-pdf.png](mockups/v7-dark-media-pdf.png)（深色图片/PDF 悬浮胶囊结构参考）

## 开发期快速对照用法

- **实时样式热重载**：传入 `--dev-tokens native/theme/design-tokens.json`，保存 JSON 后预览窗口即时刷新。
- **窗口叠图对照**：传入 `--mockup docs/design/mockups/v9-mono-code-table.png`（`Ctrl+Alt+M` 开关、`Ctrl+Alt+[`/`]` 调透明度、`Ctrl+Alt+D` 左右分屏对照）。
- **一键并排差异图**：运行 `scripts/Compare-Mockup.ps1` 生成三联对比图。
