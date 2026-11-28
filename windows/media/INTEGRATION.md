# PreviewMedia: native decoder contract

Build only the CLI with `scripts/Build-PreviewMedia.ps1 -OutputFile <existing-directory>\PreviewMedia.exe`. The package uses the same build. Run `python scripts/test-extended-formats.py` on Windows with x64 MSVC, the Windows SDK with C++/WinRT, and Pillow (test-only, listed in `scripts/benchmark/requirements.txt`). The test measures lifetime peak private commit and wall time, not working set.

## Host and viewer handoff

`PreviewMedia.exe <mode> <absolute local input> <new local output>` returns zero and one JSON record on success. Resolve and validate the record before making the temporary output visible to the viewer. Nonzero exit means the preview is unavailable; do not fall back to sending the original file to the viewer.

- Map `.jpg/.jpeg` to `jpeg` (JPEG output), `.png` to `png`, and `.webp`, `.bmp`, `.gif`, `.ico`, `.tif/.tiff`, `.pdf` to `webp`, `bmp`, `gif`, `ico`, `tiff`, `pdf` respectively (all PNG output). MP4 retains `poster` (PNG output).
- `width` / `height` are oriented source dimensions. For PDF, these are the first page's dimensions in whole DIPs (rounded up); only PDF returns `pageCount`. `imageWidth` / `imageHeight` are actual output pixels: at most 2048 per side and 3,000,000 pixels. The derivative is at most 12 MiB.
- Keep the same routing for the Better-Codex file tree and Windows Explorer/desktop. In `PreviewRequest.Stage`, route the new formats through the worker, not the existing raw-copy path, and use separate source and derivative limits. In `MediaWorker.TryPrepare`, allow the larger source dimensions for JPEG/PDF and validate PDF's positive integer `pageCount`. Keep the host's cancellation and request-directory cleanup; its deadline can be shorter than the worker's.

## Limits and compatibility

- Still images and PDF: 32 MiB input. JPEG/PDF source dimensions: 12000 per side, 50,000,000 pixels (whole DIPs for PDF). PNG, the extended still-image codecs and video retain an 8192-per-side / 12,000,000-pixel raster limit. JPEG never falls back to a full-size decode above that raster limit.
- The worker fails closed if it cannot install its protections: 160 MiB of private commit for still images/PDF and a five-second watchdog for all modes. Input and output paths must be local regular disk paths without reparse points; offline/recall files are rejected. Use a private staging directory on a filesystem supporting Windows delete-on-close publication (e.g. NTFS).
- WebP needs Microsoft's WIC codec, which may be delivered by Windows as [WebP Image Extensions](https://learn.microsoft.com/en-us/windows/win32/wic/native-wic-codecs). There is no bundled or alternate codec. Animated WebP/APNG are rejected; GIF and TIFF return only their first image, ICO chooses the largest entry, and PDF only renders page one. Unsupported variants and files that exceed decoder budgets fail without a partial output.
