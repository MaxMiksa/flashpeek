# PNG / PDF 首绘与关窗回收

## 手动启动

在 GitHub Actions 打开 [FlashPeek Benchmark](https://github.com/MaxMiksa/flashpeek/actions/workflows/benchmark.yml)，
点 **Run workflow**，选择包含本流程的分支，并设置：

- **suite**：`observations`，只测候选版本，不同于 `both`（后端＋Explorer 桌面配对对照）。
- **baseline**：留空。**candidate**：留空则使用所选工作流提交；也可填写兼容当前基准驱动的 tag、分支或 SHA。
- **observations_smoke**：首次保持勾选，小型透明 PNG 和两页 PDF 各测一轮，仅校验仪器。取消勾选则测 12 MP 透明 PNG 和 24 页 PDF，各五轮。配对套件的 **trials** 不影响此套件。

仅通过手动 `workflow_dispatch` 启动，不在本机运行，也不随推送、PR 或发布触发。
Windows 托管运行器从候选提交构建便携包（固定 NSH 0.7.2），在不切换到前台的独立 Win32 桌面测量。
入口是基准驱动经正常启动器发请求，不启动托盘，不模拟 Explorer 空格。
每轮预览进程冷启动，素材文件缓存预热；驱动的衍生图缓存仅在该轮观测结束后清空，不干预关闭后的内存读数。

下载 `FlashPeek-Benchmark-Observations`：`refs.json` 记录候选 SHA，构建或观测失败时也会保留已生成的日志和数据。
成功的 smoke 应在 `observations.jsonl` 中包含 PNG、PDF 各一条 `verified: true` 的记录，
各有 0 / 1 / 3 / 15 秒四个采样点，末尾清理记录无残留进程和会话。

## 读数口径

- `window_appeared_ms`：发请求到首次枚举到该进程树内可见的 NSH 窗口，不用标题判断。
- `first_content_paint_ms`：同一起点，到该窗口客户区首次采到四个位置正确的素材色块；
  PDF 要匹配首页而不是其他页，标题、控件与空白不算。`paint_capture_ms` 单记采样成本，
  `preview_internal_ready_ms` 和 `request_staged_ms` 是独立的驱动读数。这不是显示器光学
  首帧或可交互性测试。如果候选占位和正片在探针上不可区分（例如同图放大），不得把
  此像素匹配当作正片来源证明；对照试验须先增加能区分二者的判据。
- `memory_before_close` 对照 `memory_after_hide`：首绘和 ready 后固定保持 250 ms，
  正常请求关闭。以首次观察到窗口隐藏为 0 秒，在 0 / 1 / 3 / 15 秒读 `private_bytes`
  与 `working_set_bytes`。原始数据记录每次实际偏移、采集时长及 PID。全树按
  [Windows Job 成员](https://learn.microsoft.com/en-us/windows/win32/procthread/job-objects)
  统计，涵盖脱离已退出父进程的子孙，不含基准驱动、监听器或树外系统服务。
  `Working Set` 可能重复计共享页；空树记 0，读数不完整记 `null`。等待期间不重置、
  不强制终止，也不因提前归零而跳过后续采样。

原始数据在 `observations.jsonl`；`verified: false` 不计入有效样本。
Smoke 只做仪器校验，不据此判定性能收益。
