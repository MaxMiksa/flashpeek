"""Check the staged public tree, not untracked files or unstaged edits."""
import csv
import io
import posixpath
import re
import subprocess
from pathlib import Path
from urllib.parse import unquote

ROOT = Path(__file__).resolve().parents[1]
DATA = "docs/benchmarks/preview-v1/"
REPORTS = {"public.csv", "current.csv", "trials.csv", "recheck-trials.csv"}
PRODUCTS = {"FlashPeek", "WinQuickLook", "QuickLook", "PowerToys Peek"}
LOCAL = re.compile(r"(?i)(?:[a-z]:[\\/]+(?:apps|users|documents and settings)[\\/]|/(?:home|Users)/[a-z0-9._-]+/)")
PRIVATE = re.compile(r"(?i)(?:^|/)(?:internal|private|\.agents|dist|test-data|space-trace|benchmark-dashboard)/"
                     r"|(?:^|/)(?:AGENTS\.(?:local|override)\.md|raw\.jsonl|review\.json|baseline-v[^/]+\.json)$")
LINK = re.compile(r'\]\(([^)\s]+)\)|\b(?:href|src|srcset)="([^"]+)"')


def git(*args):
    return subprocess.check_output(["git", *args], cwd=ROOT).decode("utf-8")


def staged_text(paths):
    selected = [p for p in paths if p.endswith((".md", ".txt", ".py", ".ps1", ".yml", ".json",
                                               ".csv", ".svg", ".mjs", ".yaml", ".cpp", ".h"))]
    # Use object IDs rather than interpreting filenames as git revision syntax.
    data = "".join(paths[p] + "\n" for p in selected).encode()
    stream = io.BytesIO(subprocess.check_output(["git", "cat-file", "--batch"], input=data, cwd=ROOT))
    for path in selected:
        size = int(stream.readline().split()[2])
        yield path, stream.read(size).decode("utf-8-sig")
        if stream.read(1) != b"\n":
            raise ValueError("Invalid git object stream")


def main():
    paths = {}
    for record in git("ls-files", "--stage", "-z").split("\0"):
        if not record:
            continue
        meta, path = record.split("\t", 1)
        _, oid, stage = meta.split()
        if stage != "0":
            raise SystemExit("Resolve staged conflicts first")
        paths[path] = oid

    errors = []
    # Optional literal terms stay outside the public tree and are never logged.
    local = ROOT / git("rev-parse", "--git-path", "info/flashpeek-private-terms").strip()
    terms = local.read_text("utf-8-sig").splitlines() if local.is_file() else []
    filters = [re.compile(r"(?<![a-z0-9])" + re.escape(t.strip()) + r"(?![a-z0-9])", re.I)
               for t in terms if t.strip()]
    reports = {DATA + name for name in REPORTS}
    for path in paths:
        if PRIVATE.search(path) or (path.startswith("docs/benchmarks/") and path not in reports):
            errors.append(f"{path}: unexpected local artifact")
    for missing in reports - paths.keys():
        errors.append(f"{missing}: missing public dataset")

    for path, text in staged_text(paths):
        if LOCAL.search(text) or any(pattern.search(text) for pattern in filters):
            errors.append(f"{path}: workstation path or private term")
        if path in reports:
            rows = list(csv.DictReader(io.StringIO(text)))
            if not rows or any(row.get("app") not in PRODUCTS or None in row for row in rows):
                errors.append(f"{path}: invalid public product data")
        if not path.endswith(".md") or path.startswith("native/theme/fixtures/"):
            continue
        for i, line in enumerate(text.splitlines(), 1):
            for md, html in LINK.findall(re.sub(r"`[^`]*`", "", line)):
                url = (md or html).split("#", 1)[0]
                if not url or ":" in url:
                    continue
                target = posixpath.normpath(posixpath.join(posixpath.dirname(path), unquote(url)))
                if target not in paths and not any(p.startswith(target + "/") for p in paths):
                    errors.append(f"{path}:{i}: missing relative link target")
    if errors:
        raise SystemExit("\n".join(errors))
    print("Public tree: staged paths, document links and benchmark products OK.")


if __name__ == "__main__":
    main()
