"""Check the installer inputs without building or running an installer."""

import argparse
from collections import Counter
import json
from pathlib import Path
from zipfile import ZipFile


def require(ok, message):
    if not ok:
        raise SystemExit(message)


def verify(output):
    scripts = Path(__file__).resolve().parent
    version = json.loads((scripts.parent / "app/nsh.json").read_text(encoding="utf-8-sig"))["version"]
    template = (scripts / "Preview.iss").read_text(encoding="utf-8-sig")
    actual = (output / "FlashPeek.iss").read_text(encoding="utf-8-sig")
    require(actual.strip() == template.replace("@FLASHPEEK_VERSION@", version).strip(),
            "Generated FlashPeek.iss is stale; rebuild the selected output.")
    setup = actual.split("[Setup]", 1)[1].split("\n[", 1)[0].splitlines()
    require({"AppName=FlashPeek", "AppId=dev.flashpeek.windows", "OutputBaseFilename=FlashPeek-Setup"} <= set(setup),
            "Installer does not use the FlashPeek identity.")
    # Only these exceptions are intentional: the installed marker lives outside
    # the portable tree; the root icon is selected at install time.
    rules = [s.strip() for s in actual.split("[Files]", 1)[1].split("\n[", 1)[0].splitlines()
             if s.strip() and not s.lstrip().startswith(";")]
    require(rules == [
        r'Source: "FlashPeek\*"; DestDir: "{app}"; Excludes: "install-manifest.json,\preview.ico"; Flags: ignoreversion recursesubdirs createallsubdirs',
        r'Source: "FlashPeek\preview-light.ico"; DestDir: "{app}"; DestName: "preview.ico"; Flags: ignoreversion; Check: not UseDarkIcon',
        r'Source: "FlashPeek\preview-dark.ico"; DestDir: "{app}"; DestName: "preview.ico"; Flags: ignoreversion; Check: UseDarkIcon',
        r'Source: "installer-input\install-manifest.json"; DestDir: "{app}"; Flags: ignoreversion',
    ], "Installer file selection changed: review the payload and the two theme branches.")

    product = output / "FlashPeek"
    files = {p.relative_to(product).as_posix() for p in product.rglob("*") if p.is_file()}
    required = {"FlashPeek.exe", "FlashPeek.Runner.exe", "FlashPeekRequestHost.exe", "FlashPeekUpdater.exe",
                "FlashPeekHotkey.exe", "FlashPeekMedia.exe", "preview.ico", "preview-light.ico", "preview-dark.ico",
                "LICENSE.txt", "NSH-LICENSE-APACHE.txt", "THIRD-PARTY-NOTICE.txt", "CONFIG-PARSER-LICENSES.txt",
                "ICON-LICENSE.txt"}
    for bundle in ("nsh", "nsh-independent"):
        required.update(f"{bundle}/{name}" for name in ("app.json", "bundle.nshc", "capabilities.json", "icon.ico"))
    require(required <= files, f"Missing mandatory installer inputs: {sorted(required - files)}")
    require(not any(Path(s).name.lower() == "install-manifest.json" for s in files),
            "Installed marker mixed into portable payload.")
    with ZipFile(output / "FlashPeek.zip") as archive:
        names = [entry.filename for entry in archive.infolist() if not entry.is_dir()]
        roots = [s[:-len("FlashPeek.exe")] for s in names if s.split("/")[-1] == "FlashPeek.exe"]
        require(len(roots) == 1, "Portable ZIP has no unique launcher.")
        require(Counter(names) == Counter(roots[0] + s for s in files),
                "Portable ZIP and installer payload differ in file coverage.")
    marker = json.loads((output / "installer-input/install-manifest.json").read_text(encoding="utf-8-sig"))
    require(marker.get("mode") == "installed" and marker.get("version") == version
            and marker.get("channel") and marker.get("feedUrl", "").startswith("https://"),
            "Invalid installed update manifest.")
    print(f"Verified installer input coverage: {len(files)} portable files, both icon branches, "
          "one installed-only manifest. Installer execution not tested.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="Build-Preview.ps1 output directory")
    verify(parser.parse_args().output)
