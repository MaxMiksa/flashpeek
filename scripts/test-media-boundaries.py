"""Windows broker regression for unreadable video tracks and preempted probes/frames.

Run: python scripts/test-media-boundaries.py [--worker path/to/FlashPeekMedia.exe]
Requires FFmpeg, the .NET Framework compiler, and (unless --worker is used) MSVC.
"""

import argparse
import os
from pathlib import Path
import subprocess
import tempfile


def run(*args, timeout=60):
    subprocess.run(args, check=True, timeout=timeout)


def main():
    repo = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--worker", type=lambda path: Path(path).resolve(strict=True))
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="flashpeek-media-boundaries-") as scratch:
        work = Path(scratch)
        worker = args.worker or work / "FlashPeekMedia.exe"
        if not args.worker:
            run("pwsh", "-NoProfile", "-File", repo / "scripts/Build-PreviewMedia.ps1",
                "-OutputFile", worker, timeout=180)
        ff = ("ffmpeg", "-nostdin", "-v", "error", "-f", "lavfi", "-i")
        run(*ff, "sine=duration=1", "-c:a", "aac", work / "audio-only.mp4")
        run(*ff, "color=blue:s=64x40:d=1", "-c:v", "libx264", work / "good.mp4")
        # Change only the video sample entry's codec ID. Unlike a real codec
        # (e.g. FFV1), a private test fourcc won't gain an installed decoder.
        movie = bytearray((work / "good.mp4").read_bytes())
        entry = movie.index(b"stsd") + 16
        assert movie[entry:entry + 4] == b"avc1"
        movie[entry:entry + 4] = b"fpT0"
        (work / "unsupported.mp4").write_bytes(movie)
        windows = repo / "windows"
        driver = work / "MediaBoundaryTests.exe"
        version = work / "PreviewBuild.cs"
        version.write_text('internal static class PreviewBuild { internal const string Version = "test"; }')
        run(Path(os.environ["WINDIR"]) / "Microsoft.NET/Framework64/v4.0.30319/csc.exe",
            "/nologo", "/unsafe", "/warnaserror", "/optimize+", "/codepage:65001", "/platform:x64",
            "/define:PREVIEW_LIFECYCLE_AUDIT", "/reference:System.Web.Extensions.dll",
            "/reference:System.IO.Compression.dll", "/main:MediaBoundaryTests", "/out:" + str(driver),
            *windows.glob("*.cs"), version, windows / "tests/MediaBoundaryTests.cs")
        run(driver, worker)


if __name__ == "__main__":
    main()
