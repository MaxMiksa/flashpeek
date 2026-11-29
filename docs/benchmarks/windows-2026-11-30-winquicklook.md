# WinQuickLook 3.11.11 · Windows 同机补测

**WinQuickLook 空闲占用 129.8 MB 工作集 / 97.0 MB 专用内存；13 项素材中，9 项五轮均显示窗口，另外 4 项五轮均未显示。**

沿用 [Windows 文件预览基准](../windows-preview-benchmark.md) 和 [合成素材生成器](../../scripts/benchmark/fixtures.py)，不改写此前的成绩。机器仍为 Windows 11 25H2（26200.9974）、Ryzen 9 7845HX、约 32 GB 内存。微软商店安装本次未成功，测试的是 [官方 v3.11.11 标签](https://github.com/polymind-inc/WinQuickLook/releases/tag/v3.11.11) 的 x64 Release 本地构建（`be31e72`，.NET Desktop 8.0.34），不是商店包。未打包运行仅关闭遥测初始化和需要包身份的开机启动选项，没有修改快捷键、关联应用查询或预览逻辑。

与 2026-11-28 留存的素材逐字节比对：共同测试的 9 个文件中，8 个完全相同，PDF 只差生成时间戳。ZIP、文件夹、PPTX 和 1080p 视频沿用后来加入同一生成器的场景。

## 实测结果

每项 5 轮，各轮随机化文件顺序，每轮启动一个新的常驻实例。表中的打开时间是 **资源管理器发送空格到可见且标题匹配**的中位数，超时阈值 2.2 秒；内存是各轮进程树峰值专用内存的中位数，单位为十进制 MB。截图在计时之后抽查第一轮内容，不是首帧测量。

| 素材 | 标题匹配 | 耗时（ms） | 峰值专用内存（MB） | 内容抽查 |
| --- | ---: | ---: | ---: | --- |
| 2.5 KiB TXT | 0/5 | — | — | 未显示；第二次尝试也未显示（0/5） |
| 1,400 行 TypeScript | 5/5 | 87.6 | 211.8 | 代码高亮 |
| 长 Markdown | 5/5 | 84.9 | 415.3 | 源文，不是排版后的文档 |
| 600 行 Markdown 表格 | 5/5 | 62.3 | 463.7 | 源文，不是渲染后的表格 |
| 32 MiB 日志 | 5/5 | 563.7 | 496.6 | 有正文；未核验尾部 |
| 12 MP 透明 PNG | 5/5 | 131.5 | 477.1 | 图像及其编号可见 |
| 24 MP JPEG | 0/5 | — | — | 未显示 |
| 单页 PDF | 0/5 | — | — | 未显示 |
| 12 张幻灯片 PPTX | 0/5 | — | — | 未显示 |
| 文件夹（12 个子文件夹、共 300 个文件） | 5/5 | 106.0 | 453.0 | 只显示摘要，不展示子项列表 |
| ZIP | 5/5 | 182.4 | 445.3 | 显示提示，没有归档条目 |
| 1080p H.264 | 5/5 | 83.8 | 664.3 | 播放器内有画面；未测持续播放 |
| 4K H.264 | 5/5 | 112.5 | 686.2 | 播放器内有画面；不同于 Preview 的静态封面场景 |

**未显示的 4 项：**在另一次只增加异常记录、不改行为的诊断中，四项都复现了同一个问题：WinQuickLook 在显示窗口前读取本机关联应用菜单图标，拿到空图标句柄并抛出异常（[上游代码](https://github.com/polymind-inc/WinQuickLook/blob/v3.11.11/WinQuickLook/Internal/AssocHandlerHelper.cs#L59-L67)）。这不代表四种格式不受支持，也不能据此推断商店包或其他机器会同样失败。

**关窗：**45 个可见窗口均通过 Esc 自然隐藏，中位数 12.3 ms（最大 29.1 ms）。300 ms 后仍有一个进程常驻；4K 视频关窗后的中位数为 290.7 MB 工作集 / 560.4 MB 专用内存。未测完整回收时间、登录后首次启动、显示器首帧或六图连切。

时间不宜直接用来排名：此前 QuickLook 和 Peek 走命令行，WinQuickLook 走 Explorer；此外 Markdown 源文、文件夹摘要及视频播放器与其他产品对应功能的内容并不等同。

## 复跑

使用 [官方源码](https://github.com/polymind-inc/WinQuickLook/tree/v3.11.11)，克隆时加 `--recurse-submodules`。如需复现本次未打包构建，在上游的 `WinQuickLook/App.xaml.cs` 中移除启动时的 App Center 初始化，把 `Application_Startup` 改为非异步方法，并用禁用开机启动菜单项替换该方法末尾的 `StartupTask.GetAsync` 和菜单选中状态初始化。然后用 .NET 8 执行 `dotnet publish WinQuickLook/WinQuickLook.csproj -c Release -p:Platform=x64 -r win-x64 --no-self-contained`。

在 Preview 仓库根目录安装 [基准依赖](../../scripts/benchmark/requirements.txt) 后运行：

```powershell
$bench = '.validation-runtime/explorer-benchmark'
python scripts/benchmark/fixtures.py "$bench/fixtures"
python scripts/benchmark/explorer_hotkey.py --exe 'D:/Apps/WinQuickLook-3.11.11/WinQuickLook.exe' `
  --fixtures "$bench/fixtures" --label 'WinQuickLook 3.11.11' `
  --output "$bench/run.jsonl" --captures "$bench/captures"
```

关闭其他会占用空格的预览器、关闭 Preview 窗口，将新打开的素材窗口切到前台，跑完前不要切走。脚本会暂时退出已运行的 Preview 快捷键监听器，并在结束时恢复。

[原始逐次记录（JSONL）](windows-2026-11-30-winquicklook.jsonl) · [同机历史数据](windows-2026-11-28-after.md)
