"""Snapshot integrity and measurement-boundary tests; no browser/contact required."""
import hashlib
import json
import unittest

import build_dashboard as bench


class DashboardTests(unittest.TestCase):
    def test_hosted_backend_initial_archive_is_pairwise(self):
        run = next(r for r in bench.hosted() if r["id"] == "46465626598")
        self.assertEqual((run["fixtures"], run["paired"], run["attempted"]), (23, 460, 460))
        self.assertTrue(all(r["baselineP95"] is not None and r["candidateP95"] is not None for r in run["rows"]))
        self.assertEqual(run["baseline"][:7], "033d5c9")
        self.assertEqual(run["candidate"][:7], "2d3a6fe")

    def test_desktop_endpoints_and_missingness_remain_distinct(self):
        rows = {r["id"]: r for r in bench.desktop()}
        self.assertNotEqual(rows["v1"]["cohort"], rows["v3"]["cohort"])
        self.assertNotEqual(rows["v3"]["cohort"], rows["v3-after"]["cohort"])
        data = rows["v1"]["result"]
        refused = next(r for r in data if r["product"] == "FlashPeek" and r["fixture"] == "document.pdf")
        self.assertIsNone(refused["metrics"].get("title_ms", {}).get("value"))
        idle = {r["product"]:r["metrics"]["idle_working_set_bytes"] for r in data if r["lane"] == "idle"}
        self.assertAlmostEqual(idle["FlashPeek"]["value"], 6.5372)
        self.assertGreater(idle["PowerToys Peek"]["value"], 100)
        self.assertEqual(idle["PowerToys Peek"]["n"], 3)
        self.assertEqual(bench.stats([0, None]), {"value": 0.0, "n": 1, "total": 2, "max": 0.0})
        self.assertIsNone(bench.p95([567] * 19))

    def test_capability_archive_does_not_enter_performance_table(self):
        self.assertNotIn("46484823632", {r["id"] for r in bench.hosted_desktop()})
        path = next(r for r in bench.source_index() if r["name"].endswith("46484823632/test-space/probe.json"))
        data = (bench.RAW / path["name"]).read_bytes()
        self.assertEqual(hashlib.sha256(data).hexdigest(), path["sha256"])
        probe = json.loads(data)
        self.assertEqual(probe["space_sent"], 6)
        self.assertEqual(len(probe["trials"]), 6)


if __name__ == "__main__":
    unittest.main()
