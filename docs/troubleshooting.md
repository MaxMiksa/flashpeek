# Troubleshooting / 常见问题

**Unsaved changes?** Keep the preview open and copy your draft to a safe local file before restarting, updating or reloading. / **有未保存内容？** 先保持预览窗口打开，把草稿另存到安全的本地文件，再重启、更新或重载。

| Symptom | Try this |
| --- | --- |
| Nothing opens after double-click | This is a tray app. Extract the entire native ZIP to a new directory and start `FlashPeek.exe`. Leave `FlashPeekWorker.exe` beside it. |
| Space does nothing or opens two viewers | Select a local text file in Explorer, leave rename/search mode and press Space without modifiers. Exit other preview listeners, including the old hotkey program. Try `.\FlashPeek.exe --read-only .\notes.txt` with an existing file to isolate shortcut problems. |
| Clipboard shortcut does nothing | Try the tray's Preview Clipboard command. If it works, another app may own Ctrl+Alt+V. A copied path string is text; copy the actual file to preview it. |
| Missing preview or playback | Make cloud files available locally first. Check the [format limits](../README.md#supported-formats). Try the file in a local player; Windows codec availability varies. Keep the worker from the same ZIP. |
| Cannot edit, save or switch | Check [size, links, read-only mode and conflicts](text-autosave.md). Preserve the draft. Restore access or free space and retry. Compare with the external version before reloading. |
| HTML opened a browser | `--read-only` alone is not a source-view switch. Use `.\FlashPeek.exe --wait --read-only .\page.html`. |
| Updating or removing the portable app | Save drafts and exit via the tray. Extract the new ZIP separately. Only remove old program files once you have checked the new version; keep personal files. See [local settings](privacy.md). |

## 中文

- **双击没窗口**：原生版默认进入托盘。完整解压到新目录，双击 `FlashPeek.exe`，保留同版本的 `FlashPeekWorker.exe`。
- **空格无反应或打开两次**：退出重命名和搜索框，选中本地文本，单按空格。退出其他预览工具和旧版快捷键监听器。用上表命令直接打开已有文件，区分快捷键与文件问题。
- **剪贴板快捷键失效**：试用托盘菜单；若菜单正常，可能有热键冲突。复制路径得到的是文字，要预览文件请复制文件本身。
- **部分格式失败**：先将云端文件下载到本机，检查[格式限制](../README.zh-CN.md#支持格式)。播放依赖系统解码器，可先用本地播放器确认。
- **不能保存或切换**：检查[只读、大小和冲突限制](text-autosave.md#中文)。先保留草稿，恢复写入权限或清理空间后重试；重载前比对外部改动。
- **HTML 打开了浏览器**：查看源码需同时使用 `--wait --read-only`。
- **升级或移除**：保存后从托盘退出，解压新版到新目录并验证。只清理确认不再使用的程序文件，勿删除个人文件。另见[本地设置](privacy.md)。

[Still stuck? / 仍未解决？](../SUPPORT.md)
