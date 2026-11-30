# FlashPeek 性能观测台

双击 `index.html` 即可打开离线看板，不需要安装依赖、登录、联网或运行应用。需要在同一网络的浏览器访问时，从仓库根目录运行 `python -m http.server 8000`，仅向可信网络提供文件，再打开 `/docs/benchmark-dashboard/`。页面不执行测试，不调用 GitHub API，不联网下载数据；外部链接仅供手动打开。

- **竞品横向**：11-28 同机三方历史观测；11-30 WinQuickLook 另列。图表保留测试入口及有效/记录数，不将不同入口、输出完整性或不同关闭方式的数字变成排名。
- **版本纵向**：FlashPeek 本地记录按计量方案分组，注明基线提交和工作树构建，标题、ready、像素和内存分开。
- **CI 后端**：按工作流和素材浏览同一台 VM 上的两版配对，记录 p50、p95、配对差与未成功的分母。
- **基线档案**：逐次 JSONL、报告、环境和 SHA-256。能力探测、人工补测和独立窗口实验仅归档，不补作正式跑分。

## 添加长期基线

1. **按需运行**：仅在性能相关变更有必要时，人工或 Agent 显式触发 GitHub Actions 的 FlashPeek Benchmark。不要用体感、窗口标题或本地结果填补 CI 桌面像素数据。单次配对跑分用同一台虚拟机，但不同工作流运行之间的绝对值不一定可比。
2. **原样留证**：下载产物；参照 [已有档案](../benchmarks/hosted/46465626598/summary.md)，将后端 `metadata.json`、`samples.jsonl`、`summary.md` 放在 `docs/benchmarks/hosted/<GitHub run id>/`。使用原报告中的两个提交、原始素材哈希和环境数据，不重新填写来源字段。桌面原始报告和 JSON 可原样存进 `docs/benchmarks/hosted-desktop/<GitHub run id>/`；只有带 `mode: "hosted-desktop-test-space"` 的配对元数据才进入桌面跑分展示，单次能力验证只进档案。仅归档合成素材或去除真实路径等敏感信息的观测数据；截图留在 CI 产物，非必要不入 Git。
3. **生成快照**：仓库根目录运行 `python scripts/benchmark/build_dashboard.py`。比较新旧结果并检验 `python scripts/benchmark/build_dashboard.py --check`。将原档案及 `data.js` 放在同一个待审提交；不要覆盖已有基线。桌面本地新口径先在生成器中显式定义来源与组别，不靠文件名把它自动并入旧趋势。

页面中的“p50”等于中位数；P95 至少需要 20 个有效读数。峰值是采到的进程集合的峰值（不是内存分配瞬时峰值），单位 MB 为 1,000,000 字节。“未测”既不是 0，也不代表不支持。
