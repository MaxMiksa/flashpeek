"""Build an isolated Explorer trace probe. Never install the probe.

Run from the workspace root on a local interactive Windows session:
  python scripts/benchmark/fixtures.py dist/space-trace/fixtures
  python scripts/benchmark/prepare_space_trace.py
  python scripts/benchmark/space_trace.py --name held --hold 60 --rounds 5
  python scripts/benchmark/summarize_space_trace.py held

The source substitutions intentionally fail closed if a marker is ambiguous.
Only the copy under dist accepts the synthetic test key. Test data is local.
"""
from pathlib import Path
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[2]
LAB = ROOT / "dist" / "space-trace"
FIELDS = ("down up selection selected inspect read readEnd inspected prep prepared decode sized "
          "layout paint commit shown blit done asyncStart asyncEnd warm kind notice cache asyncType blitUs primeStart primeJob adopted").split()
TAG = 0x46505338


def prepare():
    src = LAB / "src"
    for folder in ("native", "windows", "assets/icons"):
        shutil.copytree(ROOT / folder, src / folder, dirs_exist_ok=True)
    (src / "scripts").mkdir(exist_ok=True)
    for script in ("Build-Native", "PreviewNativeBuild", "Generate-DesignTokens"):
        name = script + ".ps1"
        shutil.copyfile(ROOT / "scripts" / name, src / "scripts" / name)
    header = r"""
#include <windows.h>
namespace probe {
struct Trace { volatile LONGLONG FIELDS; };
inline Trace empty{};
inline Trace* connect() {
    wchar_t name[128]{};
    if (!GetEnvironmentVariableW(L"FP_TRACE_MAP", name, 128)) return &empty;
    HANDLE mapping = OpenFileMappingW(FILE_MAP_WRITE, FALSE, name);
    if (!mapping) return &empty;
    auto* p = static_cast<Trace*>(MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, sizeof(Trace)));
    CloseHandle(mapping);
    return p ? p : &empty;
}
inline Trace& t = *connect();
inline LONGLONG now() { LARGE_INTEGER q; QueryPerformanceCounter(&q); return q.QuadPart; }
}
""".replace("FIELDS", ", ".join(FIELDS))
    (src / "native/Trace.h").write_text(header)
    def edit(file, changes):
        path = src / "native" / file
        body = path.read_text(encoding="utf-8-sig")
        for old, new in changes:
            if body.count(old) != 1:
                raise ValueError((file, old, body.count(old)))
            body = body.replace(old, new)
        path.write_text('#include "../Trace.h"\n' + body, encoding="utf-8")

    edit("ui/main.cpp", [
        ("if ((key.flags & LLKHF_INJECTED) != 0)", f"""if (&probe::t == &probe::empty || !(key.flags & LLKHF_INJECTED) ||
            key.dwExtraInfo != {TAG} || key.vkCode != VK_SPACE)"""),
        ("if (key.vkCode == VK_SPACE || key.vkCode == VK_ESCAPE) {", """if (isDown) probe::t.down = qpcNow();
        if (isUp) probe::t.up = qpcNow();
        if (key.vkCode == VK_SPACE || key.vkCode == VK_ESCAPE) {"""),
        ("ExplorerSelectionSnapshot initial;", "probe::t.selection = probe::t.primeStart = qpcNow(); ExplorerSelectionSnapshot initial;"),
        ("const auto path = initial.paths.front();", "probe::t.selected = probe::t.primeJob = qpcNow(); const auto path = initial.paths.front();"),
        ("ExplorerSelectionSnapshot selection;", "if (!probe::t.primeStart) probe::t.selection = qpcNow(); ExplorerSelectionSnapshot selection;"),
        ("if (openHtmlInBrowser(path)) return;", """probe::t.selected = qpcNow();
            if (openHtmlInBrowser(path)) return;"""),
        ("applyResidencyMode(loadResidencyMode(), false)", "applyResidencyMode(ResidencyMode::Smart, false)")
    ])
    edit("core/FileInspector.cpp", [
        ("// Read exactly the preview budget", "probe::t.read = probe::now(); // Read exactly the preview budget"),
        ("PreviewDocument inspectFile(const std::wstring& input, bool readOnly, bool zh) {",
         """PreviewDocument inspectFile(const std::wstring& input, bool readOnly, bool zh) {
         struct EndRead { ~EndRead(){ if (probe::t.read) probe::t.readEnd = probe::now(); } } endRead;""")
    ])
    markers = {k:v for k,v in zip("inspect inspected prepStart decode sized layout paintStart commitStart presentStart focusStart done".split(),
                                   "inspect inspected prep decode sized layout paint commit shown blit done".split())}
    changes = [(f"const auto {var} = qpcNow();", f"const auto {var} = qpcNow(); probe::t.{field} = {var};")
               for var,field in markers.items()]
    changes += [
        ("StageTimings measured{};", "probe::t.read = 0; probe::t.readEnd = 0; probe::t.warm = smartWarm_; StageTimings measured{};"),
        ("const auto prepUs = job", "probe::t.prepared = qpcNow(); const auto prepUs = job"),
        ("timings_ = measured;", """timings_ = measured;
        probe::t.blitUs = static_cast<LONGLONG>(showBlitUs_);
        probe::t.kind = static_cast<int>(doc_.kind);
        probe::t.notice = static_cast<int>(doc_.noticeKind);
        probe::t.cache = lastCacheHit_;"""),
        ("if (ready && job->decodeEnd) timings_.decodeUs", """if (ready && job->decodeEnd) {
                    probe::t.asyncType = 3;
                    probe::t.asyncStart = job->decodeStart;
                    probe::t.asyncEnd = job->decodeEnd;
                }
                if (ready && job->decodeEnd) timings_.decodeUs"""),
        ("richRequest_ = request;", """if (opening_) { probe::t.asyncType = 1; probe::t.asyncStart = qpcNow(); }
    richRequest_ = request;"""),
        ("} else redraw();\n}\n\nbool PreviewWindow::waitForContent", """} else redraw();
    if (probe::t.asyncType == 1 && !probe::t.asyncEnd) probe::t.asyncEnd = qpcNow();
}

bool PreviewWindow::waitForContent"""),
        ("std::thread([job = folderTotals_", """probe::t.asyncType = 2; probe::t.asyncStart = qpcNow();
                    std::thread([job = folderTotals_"""),
        ("auto totals = std::exchange(folderTotals_, {});", "probe::t.asyncEnd = qpcNow(); auto totals = std::exchange(folderTotals_, {});")
    ]
    edit("ui/PreviewWindow.cpp", changes)
    capture = src / "scripts/benchmark"
    capture.mkdir(exist_ok=True)
    original = ROOT / "scripts/benchmark"
    shutil.copyfile(original / "Build-BenchCapture.ps1", capture / "Build-BenchCapture.ps1")
    # Only first presentation is required. Keep the observer alive briefly for sparse text.
    code = (original / "bench_capture.cpp").read_text(encoding="utf8")
    code = code.replace("gridSide = 7;", "gridSide = 31;").replace("freq * 250)", "freq * 70)").replace("freq * 750)", "freq * 150)")
    (capture / "bench_capture.cpp").write_text(code, encoding="utf8")
    subprocess.run(["pwsh", "-NoProfile", "-File", capture / "Build-BenchCapture.ps1",
                    "-OutputDir", LAB / "capture"], check=True)
    subprocess.run(["pwsh", "-NoProfile", "-File", src / "scripts/Build-Native.ps1",
                    "-OutputDir", LAB / "bin"], check=True)
    (LAB / "bin/FlashPeek.exe").replace(LAB / "bin/SpaceProbe.exe")


if __name__ == "__main__":
    import os
    codecs = ROOT / 'dist/vcpkg/installed/x64-windows-static'
    if (codecs / 'lib/archive.lib').exists():
        os.environ.setdefault("FLASHPEEK_CODECS", str(codecs))
    prepare()
