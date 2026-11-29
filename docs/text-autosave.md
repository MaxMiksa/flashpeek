# Text autosave: Windows memory check

Enabling editing did not materially increase memory when showing the same source text. These local measurements predate the integration with formatted Markdown. They cover only the Preview process, not an external host session or peak memory during extended editing.

- **4 KiB Markdown:** private memory 82.81 → 82.68 MiB; working set 92.43 → 91.76 MiB.
- **128 KiB TXT:** private memory 82.20 → 81.01 MiB; working set 87.32 → 87.50 MiB.

Both versions used the NSH 0.7.2 prebuilt Windows runner. For each file and version, the test started a fresh process twice. After the window was ready, it waited 700 ms and sampled eight times at 140 ms intervals per launch; the numbers are medians. No typing occurred during those measurements. A separate native-window test confirmed automatic write-back, undo and redo, and preservation of an external edit when a save conflicted.
