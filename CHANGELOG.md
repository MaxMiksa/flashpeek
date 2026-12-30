# Changelog / 版本记录

For downloads and earlier builds, see [Releases](https://github.com/MaxMiksa/flashpeek/releases). / 下载与早期版本见发布页。

## 0.4.0

- Preview flattened RGB and grayscale PSD images and extract read-only text from EPUB documents. / 支持预览 RGB 和灰度 PSD 的合成图，并以只读方式提取 EPUB 文本。
- Load worksheets on demand and limit buffered reads for large images. / 按需加载工作表，限制大图读取缓冲区。
- Explorer previews start on Space key-down. Reuse verified Explorer views, defer workbook tab preparation, and reclaim inactive previews. / 按下空格即触发预览，复用已验证的资源管理器视图，延后工作表标签准备并回收闲置预览资源。
- Preview v1.1 publishes desktop measurements and trial data for the identified build, not a new measurement of the released ZIP. / 公开指定构建的桌面测量与逐次数据，并非已发布 ZIP 的复测。
- Portable packages now include icon attribution and a third-party notice index. / 便携包新增图标署名与第三方声明索引。

## 0.3.1

- Explicit local HTML opens can launch the default browser. Use `--wait --read-only` to inspect source. / 本地 HTML 默认可交给浏览器，查看源码请同时使用这两个参数。
- Improved Markdown and Word rendering, viewport updates and asynchronous parsing. / 优化 Markdown、Word 渲染、视口更新及异步解析。

## 0.3.0

- Native portable distribution. Start `FlashPeek.exe` and keep `FlashPeekWorker.exe` alongside it. Do not mix with the old hotkey listener. / 改用原生便携版，保留同目录的辅助程序，不与旧版快捷键监听器混用。
