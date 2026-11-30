# FlashPeek Windows backend benchmark

Baseline: `033d5c970a856eaaad90b5c4253339a09fa7b237`; candidate: `2d3a6fe44be89a24617ac4379abf38a4594c6ab1`.

Comparable pairs: **460/460**. Timed: request worker startup, preview preparation, and cleanup; **not** Explorer, viewer, first pixels, playback, or memory. Hosted runner variance may affect results; slowdown flags are advisory. P95 requires 20 samples. Raw attempts and environment/fixture hashes are in the artifact.

| Fixture | Valid comparable pairs / attempts | Baseline p50 / p95 (ms) | Candidate p50 / p95 (ms) | Paired median Δ (ms / %) | Observation |
| --- | ---: | ---: | ---: | ---: | --- |
| small.txt | 20 / 20 | 102.5 / 107.1 | 102.0 / 107.7 | -0.2 / -0.2% | — |
| code.ts | 20 / 20 | 106.8 / 111.2 | 107.7 / 111.3 | +0.4 / +0.4% | — |
| reading.md | 20 / 20 | 106.6 / 110.6 | 106.2 / 111.4 | -0.6 / -0.5% | — |
| table.md | 20 / 20 | 103.5 / 108.5 | 104.4 / 108.4 | +1.4 / +1.4% | — |
| log-8m.log | 20 / 20 | 111.6 / 116.1 | 111.5 / 115.6 | +0.4 / +0.4% | — |
| log-32m.log | 20 / 20 | 111.7 / 115.6 | 112.4 / 115.9 | +0.0 / +0.0% | — |
| small.png | 20 / 20 | 109.3 / 111.6 | 110.7 / 117.6 | +1.6 / +1.4% | — |
| large.png | 20 / 20 | 250.1 / 257.2 | 250.7 / 256.2 | -0.5 / -0.2% | — |
| large.jpg | 20 / 20 | 170.5 / 177.9 | 171.3 / 175.6 | +0.4 / +0.2% | — |
| oversize.jpg | 20 / 20 | 198.8 / 203.3 | 200.2 / 204.6 | -0.7 / -0.3% | — |
| orientation.jpg | 20 / 20 | 155.7 / 160.3 | 156.4 / 162.0 | +0.9 / +0.6% | — |
| document.pdf | 20 / 20 | 272.3 / 280.6 | 273.1 / 280.9 | -2.8 / -1.0% | — |
| document.docx | 20 / 20 | 126.6 / 131.9 | 125.4 / 130.3 | -1.5 / -1.2% | — |
| workbook.xlsx | 20 / 20 | 163.9 / 169.6 | 163.7 / 171.5 | +0.8 / +0.5% | — |
| slides.pptx | 20 / 20 | 300.8 / 310.1 | 301.9 / 305.9 | +1.1 / +0.4% | — |
| word97.doc | 20 / 20 | 118.7 / 124.6 | 120.6 / 123.7 | +1.1 / +0.9% | — |
| archive.zip | 20 / 20 | 123.4 / 128.4 | 124.8 / 127.3 | +0.9 / +0.8% | — |
| folder-overview | 20 / 20 | 106.1 / 111.2 | 106.5 / 109.2 | +0.2 / +0.2% | — |
| video-4k.mp4 | 20 / 20 | 270.4 / 281.8 | 270.1 / 277.3 | +0.2 / +0.1% | — |
| video-4k-poster.mp4 | 20 / 20 | 252.4 / 259.1 | 251.2 / 264.2 | -2.5 / -1.0% | — |
| audio.wav | 20 / 20 | 135.7 / 141.8 | 137.1 / 143.8 | -0.2 / -0.1% | — |
| broken.png | 20 / 20 | 106.2 / 115.7 | 106.1 / 110.3 | -0.6 / -0.6% | — |
| unsupported.bin | 20 / 20 | 96.5 / 99.9 | 95.7 / 99.7 | -0.3 / -0.3% | — |
