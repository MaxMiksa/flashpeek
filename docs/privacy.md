# What FlashPeek reads and writes / 数据与隐私

This describes the native Windows build. It does not cover third-party hosts, browsers, Windows services or the websites you visit. / 本文说明 Windows 原生版自身的行为，不代表外部宿主、浏览器、系统服务或网站的行为。

## Files and input / 文件与输入

- **Space.** The tray app uses a Windows keyboard hook to detect the preview gesture in Explorer and on the desktop. It queries the shell for the selection and opens the selected item locally. Smart mode prepares the viewer when Explorer comes forward; it does not open a preview for every nearby file.
- **Clipboard.** Ctrl+Alt+V, the tray command or `--clipboard` requests one preview, not a clipboard history. A copied file selection can open the first actual file; text and bitmap snapshots are read-only. Normal Copy and Paste also use the system clipboard.
- **Local paths.** The app reads content, metadata and, as appropriate, directory entries, adjacent filenames and changes to the open source. Rendering can use the worker process, Windows codecs and cached shell thumbnails. Closing the window does not guarantee immediate eviction from memory.
- **Writes.** Viewing alone does not save edits. Editing can [write back automatically](text-autosave.md). Replacement uses a same-directory `.flashpeek-…` temporary file and may leave a `.original` recovery file if interrupted. Check for unsaved work before removing anything. The tray mode is stored as `HKCU\Software\FlashPeek\ResidencyMode`; removing the program directory does not reset it.
- **Host snapshots.** The host stages data under `%APPDATA%\dev.flashpeek.windows\requests`. FlashPeek reads the staged copy and writes [reply markers](host-protocol.md#handle-replies). The host is responsible for cleanup. A CLI path instead grants access to the actual local file.

托盘通过 Windows 键盘钩子识别资源管理器或桌面的预览按键，并向系统查询选区。智能预热只准备预览组件。剪贴板预览由快捷键、菜单或命令触发，不建立剪贴板历史；复制文件时可能打开第一个原文件，文本和位图快照只读。普通复制、粘贴也会使用系统剪贴板。

预览会按需读取内容、属性、目录项、相邻文件名和源文件变化，可能使用辅助进程、系统解码器或缩略图缓存。关闭窗口不等于立即清空内存。仅查看不会保存；[进入编辑后可能自动写回](text-autosave.md#中文)。保存时在原目录创建临时文件，中断后可能留下恢复副本，请先确认内容。常驻模式保存在上述注册表位置，移除程序目录不会重置它。

宿主快照放在上述应用数据目录，由宿主负责清理；FlashPeek 读取快照并写入回执。通过 CLI 传入实际路径则能访问原文件。

## Network and handoffs / 联网与外部程序

The tray's **Check for updates** requests a [release manifest](https://github.com/MaxMiksa/flashpeek/releases/latest/download/flashpeek-update.json) from GitHub. It does not send the selected document or clipboard as the update payload. Network services can see connection metadata such as your IP address. Ordinary preview rendering does not require a file upload.

Local HTML can open in the default browser, where scripts and network requests may run. Use `FlashPeek.exe --wait --read-only page.html` for source. Opening an item in another app, using a synced folder, or publishing an issue is outside the viewer's control. [Report vulnerabilities privately](../SECURITY.md).

托盘「检查更新」会向 GitHub 请求版本清单，不会把选中文件或剪贴板作为更新内容发送。服务方可以看到 IP 等连接信息。常规预览不需要上传文件。HTML 可能交给浏览器执行脚本、发起网络请求；只看源码请同时使用 `--wait --read-only`。其他应用、同步目录和公开反馈另有数据边界。[私下报告漏洞](../SECURITY.md)。

The project READMEs embed third-party badges and view counters. These are web resources, not requests made by the native app. / 项目主页嵌入第三方徽章和访问计数图片，这些网页资源与原生程序的网络请求无关。
