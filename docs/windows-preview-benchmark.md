# Windows 文件预览基准

对外竞品对比使用 [Preview v1.1 统一桌面度量](unified-preview-v1.md)。下文的 CI 性能回归是独立实验，不可与 Preview v1.1 合并。

在 GitHub Actions 手动运行 [FlashPeek Benchmark](../.github/workflows/benchmark.yml)，按[触发规则](../scripts/benchmark/AGENTS.md)选范围。只比较含原生构建入口的版本。

- `candidate` 留空使用工作流所在提交；`baseline` 留空只测单版。
- `smoke` 选 5 个样本，关闭则测完整 21 个。每个样本热打开 `trials` 次（5–40，至少 20 次才报告 p95）。
- `stress_rounds` 默认为 0；设为正数时对候选版追加桌面快切验收。
- 对外统一用 Smart 模式：后台空闲取冷态内存，打开速度取资源管理器前台预热后的热打开。详见[测量口径](unified-preview-v1.md)。

## 提交证据

记录两个提交、构建选项、系统环境、样本、失败和原始尝试。只比较同一测试入口和指标，注明预热及缓存条件。不要把 CI 的内部计时、窗口标题或成功启动当作桌面正文上屏。分享前移除用户名、完整路径和窗口画面。
