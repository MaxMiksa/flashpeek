"""Make a disposable, instrumented copy of a portable package, never patch dist."""
import argparse
import io
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import zipfile


def instrument(src):
    def replace(old, new):
        nonlocal src
        if src.count(old) != 1:
            raise ValueError("Unsupported source revision: " + old)
        src = src.replace(old, new)
    replace("function App() {", '''const benchTrace:Record<string,number> = {module:Date.now()};
function App() { benchTrace.mount = Date.now();''')
    replace('writeFile(join(dir, kind), "")', 'writeFile(join(dir, kind), kind === "presented" ? JSON.stringify(benchTrace) : "")')
    for name, anchor in [
        ("load", "const status = await waitForRequest("), ("stat", "let payload = await readFile(request,"),
        ("read", "const value = JSON.parse(payload);"), ("validate", "const sep = next.body !== undefined"),
        ("prefsAndFeatures", "const [stopped, present] = await Promise.all("),
        ("rechecked", "if (stopped || !present)"), ("sized", "const frame = work && previewFrame("),
        ("mounted", "win.show();"), ("title", 'win.set({title: next.name'),
        ("painted", 'const request = paintedRequest = f.request;')
    ]:
        replace(anchor, "benchTrace."+name+" = Date.now(); "+anchor)
    return src


def main():
    p = argparse.ArgumentParser(description=__doc__)
    for name in ("package", "output", "nsh"):
        p.add_argument("--"+name, required=True, type=Path)
    p.add_argument("--revision")
    args = p.parse_args()
    repo = Path(__file__).resolve().parents[2]
    if args.output.exists():
        raise FileExistsError(args.output)
    with tempfile.TemporaryDirectory(prefix="preview-trace-") as td:
        temp = Path(td)
        if args.revision:
            rev = subprocess.check_output(["git","rev-parse","--verify","--end-of-options",args.revision+"^{commit}"],
                                          cwd=repo,text=True).strip()
            tree = subprocess.check_output(["git","archive","--format=zip",rev,"app","assets"], cwd=repo)
            with zipfile.ZipFile(io.BytesIO(tree)) as z:
                z.extractall(temp)
        else:
            shutil.copytree(repo/"app",temp/"app",ignore=shutil.ignore_patterns(".nsh"))
            shutil.copytree(repo/"assets",temp/"assets")
        entry = temp/"app/App.tsx"
        entry.write_text(instrument(entry.read_text(encoding="utf-8")), encoding="utf-8")
        env = dict(os.environ, PATH=os.environ["SystemRoot"]+"\\System32")
        subprocess.run([args.nsh.resolve(),"build","--release"], cwd=entry.parent,env=env,check=True)
        bundle = entry.parent/".nsh/out/bundle.nshc"
        shutil.copytree(args.package,args.output)
        for d in ("nsh","nsh-independent"):
            shutil.copyfile(bundle,args.output/d/bundle.name)


if __name__ == "__main__":
    main()
