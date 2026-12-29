# Editing and saving local text

[中文](#中文)

**To inspect a file without changing it**, use `flashpeek --read-only <path>`. For local HTML source, use `flashpeek --wait --read-only file.html`: read-only mode alone does not prevent browser dispatch.

## What gets saved

In Explorer or the CLI, press `Ctrl+E` to edit eligible text or Markdown source. `Ctrl+S` requests an immediate save. Closing a dirty preview or switching files does not silently discard the draft.

| Mode | Files |
| --- | --- |
| Manual (`Ctrl+S`) | `.json`, `.jsonc`, `.jsonl`, `.yaml`, `.yml`, `.toml`, `.ini`, `.xml`, `.env`, `.reg`, names beginning with `.env.` (including `.env.example`), `Dockerfile`, `Makefile`, `.gitignore`, `.gitattributes` |
| Automatic | Other editable text, including Markdown, `.txt`, logs, `README`, `LICENSE`, and common code such as `.ts`, `.js`, `.py`, `.cpp`, and `.ps1`. The viewer schedules a save about 450 ms after the last edit. |
| No in-place editor | Truncated previews, read-only or hard-linked files, paths through directory links, CSV/TSV grids, SVG source, Graphviz, Office, notebooks, and [host snapshots](host-protocol.md) |

The editor does **not** validate configuration or source syntax. Opening a file for reading does not save it. Editing a source file can change it on disk before you close the preview.

## Encoding and limits

- Both the original and serialized result must fit within **160 KiB**, including a UTF-8 BOM and line endings. An oversized result is not written.
- Saves use UTF-8. A UTF-8 BOM is retained, but editable UTF-16 or GBK input is converted to UTF-8. Uniform LF and CRLF are preserved. Mixed line endings become CRLF if any CRLF was present, otherwise LF.
- If byte-for-byte encoding or mixed endings matter, use read-only mode and a dedicated editor for changes.

## Conflicts and failures

Clean local previews attempt to reload a changed source. If the source changes while you have a draft, autosave pauses. Copy the draft before reloading if you need to keep it. If the source is unavailable, restore access and retry.

Before replacing the original, FlashPeek checks its identity and version, writes and flushes a temporary file in the same directory, then checks the source again. If a save fails, keep the preview open, copy the draft, and resolve the reported problem before retrying. Discard only if you no longer need the changes.

Implementation: [file eligibility and serialization](../native/core/FileInspector.cpp) · [editor and conflict handling](../native/ui/PreviewWindow.cpp).

## 中文

只想查看可用 `flashpeek --read-only <路径>`。本地 HTML 可能交给浏览器，要看源码请用 `flashpeek --wait --read-only 文件.html`。

- **编辑与保存**：资源管理器和命令行打开可编辑文本后，按 `Ctrl+E` 编辑，`Ctrl+S` 立即请求保存。普通文本、Markdown、日志及常见源码在停止输入约 450 毫秒后尝试自动保存，不必等到关闭。
- **手动保存**：`.json`、`.jsonc`、`.jsonl`、`.yaml`、`.yml`、`.toml`、`.ini`、`.xml`、`.env`、`.reg`、以 `.env.` 开头的文件、`Dockerfile`、`Makefile`、`.gitignore` 和 `.gitattributes`。程序不验证语法。
- **只读与大小**：截断内容、只读文件、硬链接、经目录链接访问的文件、CSV/TSV 网格、SVG、Graphviz、Office、Notebook 和宿主快照不可就地编辑。原件和保存结果都不得超过 160 KiB，含 BOM 和换行。
- **编码**：保存为 UTF-8，保留原 UTF-8 BOM。可编辑的 UTF-16、GBK 会转码。统一的 LF 或 CRLF 保持不变；混合换行含 CRLF 时统一成 CRLF，否则用 LF。
- **冲突或失败**：无草稿时尝试自动重载；有草稿时暂停自动保存。保留窗口，先复制草稿再比较磁盘版本。恢复文件访问权限后重试，不要在还需要草稿时放弃修改。写入时先检查源文件身份和版本，再写入并刷新同目录临时文件，替换前再次核验。
