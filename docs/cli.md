# Command line / 命令行

Run these examples from the extracted folder in PowerShell. Substitute existing files; quote paths with spaces. / 在解压目录打开 PowerShell，替换为已有文件，含空格的路径请加引号。

```powershell
.\FlashPeek.exe --resident
.\FlashPeek.exe --read-only "C:\Samples\Meeting notes.md"
.\FlashPeek.exe --new-window .\report.pdf
.\FlashPeek.exe --wait --read-only .\page.html
.\FlashPeek.exe --clipboard
.\FlashPeek.exe --close
```

| Form | Behavior / 行为 |
| --- | --- |
| No arguments, `--resident` or `--tray` | Start the tray listener. / 无参数或任一别名启动托盘，不弹主窗口。 |
| `[--wait] [--new-window] [--read-only] <path>` | Open one file or folder. Use `--` before a name beginning with two hyphens. / 一次传一个路径，以双连字符开头时先加 `--`。 |
| `--read-only` | Disable in-place editing, not external application dispatch. / 禁用就地编辑，不阻止外部程序打开。 |
| `--wait` | Wait for dismissal rather than just a tray acknowledgement. For local HTML this selects source instead of browser dispatch. / 等待关闭；本地 HTML 按源码处理。 |
| `--new-window` | Bypass tray window reuse. Does not force a browser to open a new window. / 独立预览，不强制浏览器新建窗口。 |
| `[--wait] [--new-window] [--read-only] --clipboard` | Preview the first copied file or a read-only image/text snapshot. Do not supply a path. / 预览首个已复制文件或只读图片、文本快照，不再传路径。 |
| `--close` | Request dismissal, preferring the tray. Not a tray exit or a “close all” command. A draft can block it. / 优先请求托盘关闭预览，不退出托盘，不强制丢弃草稿。 |
| `--help` or `-h` | Print usage. / 输出用法。 |

## Scripting / 脚本调用

Without a resident instance the process may own the window until dismissal, even without `--wait`. The Windows GUI executable can return control to an interactive shell before it finishes. To observe the process result in PowerShell:

```powershell
$p = Start-Process -FilePath .\FlashPeek.exe -ArgumentList '--wait --read-only ".\notes.txt"' -Wait -PassThru
$p.ExitCode
```

**0**: normal completion or accepted request, not proof of rendering or saving. **1**: runtime error or refused request, such as a protected draft. **2**: invalid command usage. A [host](host-protocol.md) must monitor reply markers. Pass a snapshot, not a path, if access to the original is not authorized.

没有托盘实例时，进程可能一直运行到窗口关闭；交互式终端也可能提前返回提示符。可用以上方式等待进程并查看退出码。**0** 表示正常返回或请求被接受，不保证正文显示或已保存；**1** 表示运行错误或请求被拒；**2** 表示参数错误。宿主应读取回执，无权访问原件时只传快照。

## Diagnostics / 诊断

`--bench-trace <path>` emits internal timing, `--bench-warm <path> [trials]` repeats a preview (default 10, range 1–1000), and `--bench-sequence <manifest>` reads a UTF-8 list of paths, one per line, skipping blanks and `#` comments. These are not desktop frame measurements. Output may contain filenames. [Development-only switches](development.md#developer-preview-and-mockup-comparison) require a special build. [Host dismissal flags](host-protocol.md#optional-keyboard-fallback) are not global shortcuts.

以上诊断命令分别记录内部耗时、重复热打开及按 UTF-8 清单逐行预览，不等同于桌面上屏时间。输出可能包含路径，分享前请脱敏。
