# Contributing to FlashPeek / 参与贡献

For help use [Support](SUPPORT.md). For vulnerabilities use [private reporting](SECURITY.md), not a PR. Follow the [code of conduct](CODE_OF_CONDUCT.md).

1. Check [issues](https://github.com/MaxMiksa/flashpeek/issues). Discuss new formats, protocol changes or large UI changes before implementing them. Reproducible bug fixes and documentation corrections can go straight to a PR.
2. Fork the project and branch from `main`. Follow the surrounding C++20 style and the [architecture](docs/architecture.md). Share behavior across Space, CLI and host entry points. A staged snapshot stays read-only. Explain any platform or permission difference and the safe alternative.
3. Keep one change per PR. Use synthetic samples. Do not commit absolute workstation paths, personal documents, raw traces, desktop captures or local release instructions. Review the staged diff and run `python scripts/check-public.py` (Python 3.11+).
4. Open the PR against `main`. Explain the user impact and list commands, outcomes and untested areas separately. Use the [PR checklist](.github/PULL_REQUEST_TEMPLATE.md) and include sanitized before/after images for visual changes.

## What to verify / 按改动选择验收

| Change / 改动 | Verification / 验收 |
| --- | --- |
| Documentation / 文档 | Check both README links and language parity. No native build required. 核对双语入口和链接，无需构建。 |
| README screenshots / 截图 | Follow [source geometry rules](DESIGN.md#9-readme-screenshots); run `node scripts/readme-screenshots.mjs` then repeat with `--check`. 先核对原图，再生成并检查。 |
| Native / 原生 | Follow [Windows setup](docs/development.md); run `.\scripts\Test-Native.ps1` and `.\scripts\Build-Native.ps1 -OutputDir dist\native -PackageZip`. |
| Design tokens / 设计变量 | Run `.\scripts\Generate-DesignTokens.ps1` first. Include the generated header. 先生成并提交对应头文件。 |
| Focus / 焦点 | Verify [keyboard ownership on Windows](docs/development.md#window-focus-acceptance), not just visibility. 真机检查键盘去向。 |
| Performance / 性能 | Follow the [manual benchmark rules](scripts/benchmark/AGENTS.md). Ask maintainers to run privileged workflows. 由有权限的维护者手动触发。 |

## 提交步骤

先搜索已有 Issue。新增格式、协议调整或大型界面变更请先讨论。一般修复或文档纠错可直接提 PR。请遵守[社区准则](CODE_OF_CONDUCT.md)，漏洞请走[私密报告](SECURITY.md)。

从 `main` 创建分支，一次只解决一个问题。沿用相邻代码风格。空格、CLI 和宿主共用核心规则；宿主快照只读。权限或平台限制导致差异时，说明原因及替代操作。使用合成样本，不提交本机路径、私人文件、原始跟踪或桌面采集资料。

暂存后检查差异并运行 `python scripts/check-public.py`。按上表验收，向 `main` 提交 PR，分别说明用户影响、已验证和未覆盖的场景。可用中文或英文。
