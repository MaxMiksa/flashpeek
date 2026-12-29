"""Append-only follow-up evidence for the first desktop baseline, not a new full run."""
import argparse
from collections import Counter
import csv
import json
from statistics import median

from export_unified import ALLOW, APPS, BASE, EXTRA, HEADER, METRICS, PUBLIC, emit, score

RECHECK = BASE.parent / "recheck"
TRIALS = PUBLIC / "recheck-trials.csv"
CURRENT = PUBLIC / "current.csv"
VERDICTS = {"ok", "source", "metadata", "unverified", "no-window", "error"}


def read_csv(path):
    with path.open(encoding="utf-8-sig", newline="") as stream:
        return list(csv.DictReader(stream))


def targets(original):
    return {(r["app"], r["file"]) for r in original
            if r["file"] not in ("idle", "video-4k.mp4") and not (r["body_ms"] and r["private_mib"])}


def extract():
    reviews = json.loads((RECHECK / "review.json").read_text(encoding="utf-8"))
    rows = []
    for key, verdicts in reviews.items():
        app, version = APPS[key]
        if app not in ALLOW:
            raise ValueError("Private results cannot be published")
        root = (BASE.parent / 'extended' if key == 'p' else RECHECK) / key
        meta = json.loads((root / "meta.json").read_text(encoding="utf-8"))
        if meta["hz"] != 100:
            raise ValueError("Recheck requires the baseline refresh rate")
        for line in (root / "raw.jsonl").read_text(encoding="utf-8").splitlines():
            r = json.loads(line)
            name, rnd = r["name"], r["rnd"]
            timeout, reference = 8000, 4000
            if key == "p":
                if name == "log-32m.log":
                    timeout, reference = 19000, 15000
                elif name.endswith((".csv", ".docx", ".xlsx")):
                    timeout, reference = 10000, 6000
            if (r["timeoutMs"], r["referenceMs"], len(r["memory"])) != (timeout, reference, 301):
                raise ValueError(f"Different capture settings: {key}/{name}")
            verdict = verdicts[name]
            if isinstance(verdict, list):
                verdict = verdict[rnd]
            if verdict not in VERDICTS:
                raise ValueError(f"Unrecognized review: {verdict}")
            if not r["cls"]:
                verdict = "no-window"
            elif verdict == "no-window":
                raise ValueError(f"Window needs review: {key}/{rnd}/{name}")
            if verdict in ("ok", "source"):
                if name.casefold() not in r["title"].casefold() or not (root / f"{rnd}-{name}.png").is_file():
                    raise ValueError(f"Missing content evidence: {key}/{rnd}/{name}")
            result = score(r, verdict)
            # Raw source is not a rendered Markdown preview. Report separately.
            if verdict == "source":
                result["source_ms"] = score(r, "ok").get("body_ms")
            rows.append(dict(app=app, version=version, file=name, n=rnd+1,
                             timeout_ms=timeout, reference_ms=reference, **result))
    return rows


def merge(original, rows):
    expected = targets(original)
    if set((r["app"], r["file"]) for r in rows) != expected:
        raise ValueError("Expected all and only unresolved static files")
    current = []
    for original_row in original:
        app, name = original_row["app"], original_row["file"]
        if (app, name) not in expected:
            current.append(dict(**original_row, batch="v1"))
            continue
        batch = [r for r in rows if (r["app"], r["file"]) == (app, name)]
        if sorted(int(r["n"]) for r in batch) != [1, 2, 3] or any(
                r["version"] != original_row["version"] for r in batch):
            raise ValueError(f"Invalid batch: {app}/{name}")
        statuses = Counter(r["status"] for r in batch)
        result = dict(app=app, file=name, version=original_row["version"], batch="recheck",
                      status=";".join(f"{s}:{n}" for s, n in sorted(statuses.items())),
                      n=3, body_n=sum(bool(r.get("body_ms")) for r in batch))
        for field in [*METRICS, "source_ms"]:
            nums = [float(r[field]) for r in batch if r.get(field) not in (None, "") and
                    r["status"] in ("ok", "source", "unconfirmed")]
            if len(nums) >= 2:
                result[field] = round(median(nums), 3 if field.endswith("_mib") else 2)
        current.append(result)
    return current


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--extract", action="store_true", help="Read reviewed local recheck files")
    opts = parser.parse_args()
    original = read_csv(PUBLIC / "public.csv")
    rows = extract() if opts.extract else read_csv(TRIALS)
    current = merge(original, rows)
    if opts.extract:
        emit(TRIALS, HEADER + EXTRA + ["source_ms", "timeout_ms", "reference_ms"], rows)
    emit(CURRENT, HEADER + ["source_ms", "batch"], current)


if __name__ == "__main__":
    main()
