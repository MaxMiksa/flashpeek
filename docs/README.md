# FlashPeek documentation / 文档导航

[English home](../README.md) · [中文首页](../README.zh-CN.md) · [Releases / 下载](https://github.com/MaxMiksa/flashpeek/releases/latest)

## Using FlashPeek / 使用指南

| I want to… / 我想… | Read / 入口 |
| --- | --- |
| Start the tray or learn shortcuts / 启动与快捷键 | [Quick start](../README.md#quick-start) · [快速开始](../README.zh-CN.md#快速开始) · [ZIP guide / 随包说明](../windows/START-HERE.txt) |
| Check format support / 查询格式 | [Formats](../README.md#supported-formats) · [支持格式](../README.zh-CN.md#支持格式) |
| Edit safely or recover a draft / 编辑与处理冲突 | [Saving](text-autosave.md) · [保存规则](text-autosave.md#中文) |
| Understand local data and network use / 了解数据访问 | [Privacy / 隐私](privacy.md) |
| Solve a problem / 排查问题 | [Troubleshooting / 排障](troubleshooting.md) · [Support / 支持](../SUPPORT.md) · [Private report / 私密报告](../SECURITY.md) |
| Check versions and licenses / 版本与许可 | [Changelog / 版本记录](../CHANGELOG.md) · [License / 许可](../LICENSE) · [Third-party credits / 第三方声明](../THIRD-PARTY-NOTICES.md) |

## Integration / 应用接入

Use [CLI / 命令行](cli.md) for an authorized local path. To show only staged data, use [host protocol v1 / 只读宿主协议](host-protocol.md) and the [PowerShell example / 示例](../examples/preview-snapshot.ps1).

有权打开原文件时使用 CLI；只获准显示部分内容时，由宿主准备快照，不传原路径。

## Development / 参与开发

- [Contributing / 贡献指南](../CONTRIBUTING.md) · [Conduct / 社区准则](../CODE_OF_CONDUCT.md) · [Roadmap / 路线图](roadmap.md)
- [Windows build and acceptance / 构建验收](development.md) · [Architecture / 架构](architecture.md) · [Design / 设计规范](../DESIGN.md) · [Mockups / 视觉参考](design/README.md)
- [Performance / 性能原理](preview-performance.md) · [CI regression tests / 回归基准](windows-preview-benchmark.md) · [Preview v1.1 / 桌面度量](unified-preview-v1.md) · [Published results / 公开数据](benchmarks/preview-v1/current.csv)
