"""Dashboard measurement-boundary tests using synthetic benchmark archives."""
import hashlib
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

if __package__:
    from . import build_dashboard as bench
else:
    import build_dashboard as bench


class DashboardTests(unittest.TestCase):
    def setUp(self):
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.raw = root / "benchmarks"
        self.out = root / "benchmark-dashboard" / "data.js"
        self.enterContext(patch.multiple(bench, RAW=self.raw, OUT=self.out))

    def write(self, name, data):
        path = self.raw / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(data, encoding="utf-8")
        return path

    def write_rows(self, name, rows):
        return self.write(name, "".join(json.dumps(row) + "\n" for row in rows))

    def test_hosted_backend_only_counts_valid_pairs(self):
        self.write("hosted/1/metadata.json", json.dumps(dict(
            mode="hosted-backend", baseline="base", candidate="next", trials=22,
            os="Windows", image="synthetic")))
        samples = []
        for trial in range(22):
            samples.append(dict(file="document.pdf", trial=trial, side="baseline",
                                ms=10, outcome="body", warmup=False))
            if trial != 21:
                samples.append(dict(file="document.pdf", trial=trial, side="candidate",
                                    ms=8, outcome="image" if trial == 20 else "body", warmup=False))
        samples.append(dict(samples[0], ms=999, warmup=True))
        self.write_rows("hosted/1/samples.jsonl", samples)

        run, = bench.hosted()
        self.assertEqual((run["fixtures"], run["paired"], run["attempted"]), (1, 20, 22))
        row, = run["rows"]
        self.assertEqual((row["baselineP95"], row["candidateP95"], row["delta"]), (10, 8, -2))
        self.assertEqual((run["baseline"], run["candidate"]), ("base", "next"))

    def test_desktop_endpoints_and_missingness_remain_distinct(self):
        run = dict(type="run", time="synthetic")
        self.write_rows("windows-2026-11-28-main.jsonl", [
            dict(run, preview_listener=[dict(private_bytes=8_000_000, working_set_bytes=6_500_000)]),
            dict(app="Preview", lane="open", fixture="document.pdf", title_ms=None, status="refused"),
            dict(app="Preview", lane="idle", idle_working_set_bytes=0),
        ])
        self.write_rows("windows-2026-11-28-peek-standby.jsonl", [
            dict(lane="runner-standby", idle_working_set_bytes=mb * 1_000_000)
            for mb in (110, 120, 130)
        ])
        self.write_rows("windows-2026-11-30.jsonl", [run])
        self.write_rows("windows-2026-11-30-after.jsonl", [dict(run, series="main")])

        rows = {r["id"]: r for r in bench.desktop()}
        self.assertEqual(set(rows), {"v1", "v3", "v3-after"})
        self.assertNotEqual(rows["v1"]["cohort"], rows["v3"]["cohort"])
        self.assertNotEqual(rows["v3"]["cohort"], rows["v3-after"]["cohort"])
        data = rows["v1"]["result"]
        refused = next(r for r in data if r["product"] == "FlashPeek" and r["fixture"] == "document.pdf")
        self.assertIsNone(refused["metrics"]["title_ms"]["value"])
        idle = {r["product"]: r["metrics"]["idle_working_set_bytes"] for r in data if r["lane"] == "idle"}
        self.assertEqual(idle["FlashPeek"]["value"], 6.5)
        self.assertEqual((idle["PowerToys Peek"]["value"], idle["PowerToys Peek"]["n"]), (120, 3))
        self.assertEqual(bench.stats([0, None]), {"value": 0.0, "n": 1, "total": 2, "max": 0.0})
        self.assertIsNone(bench.p95([567] * 19))

    def test_capability_probe_is_indexed_but_not_a_performance_run(self):
        name = "hosted-desktop/2/test-space/probe.json"
        probe = dict(space_sent=1, trials=[dict(fixture="document.pdf")])
        self.write("hosted-desktop/2/metadata.json", json.dumps(dict(mode="capability-probe")))
        path = self.write(name, json.dumps(probe))
        self.assertEqual(bench.hosted_desktop(), [])
        source = next(row for row in bench.source_index() if row["name"] == name)
        self.assertEqual(source["bytes"], path.stat().st_size)
        self.assertEqual(source["sha256"], hashlib.sha256(path.read_bytes()).hexdigest())

    def test_clean_checkout_can_generate_empty_data(self):
        with patch("sys.argv", ["build_dashboard.py"]):
            bench.main()
        payload = self.out.read_text(encoding="utf-8")
        data = json.loads(payload.removeprefix("window.FLASHPEEK_BENCHMARKS = ").removesuffix(";\n"))
        for key in ("desktop", "hosted", "hostedDesktop", "files"):
            self.assertEqual(data[key], [])
        with patch("sys.argv", ["build_dashboard.py", "--check"]):
            bench.main()


if __name__ == "__main__":
    unittest.main()
