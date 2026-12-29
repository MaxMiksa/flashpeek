# FlashPeek
A lightweight, native file preview for Windows.

<p align="center">
  <img src="assets/hero.png" alt="Decorative banner" width="100%" />
</p>

<p align="center">
  <img src="https://img.shields.io/badge/Platform-Windows-blue" alt="Windows 11" />
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-MIT-128141" alt="MIT" /></a>
  <a href="README.zh-CN.md"><img src="https://img.shields.io/badge/Language-zh-0969da" alt="简体中文" /></a>
</p>

## Overview
Press <strong>Space</strong> to preview a file &mdash; no need to open an editor.<br />
FlashPeek keeps the original image, document &amp; media colors.

## Features
- [x] **Native rendering** — crisp text and pixel-aligned controls.
- [x] **Rich Markdown** — inline <code>code</code>, badges, and outline navigation.
- [ ] **Optional changes** — open the source document to edit.

## Quick Start
### From PowerShell

```powershell
flashpeek --read-only ".\notes.md"
```

## Supported Formats

| Category | Examples | Notes |
| :--- | :--- | :--- |
| **Documents** | `.md` `.txt` `.pdf` | Markdown, text, and paginated documents |
| **Code** | `.ps1` `.ts` `.json` | Language labels and syntax coloring |
| **Images** | `.png` `.jpg` `.webp` | Fit-to-window preview and EXIF details |
