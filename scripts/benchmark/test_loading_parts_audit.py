"""Focused offline tests (no desktop or product processes)."""
from decimal import Decimal
import unittest

from compare_loading_steps import cell, delta, samples
from loading_parts_audit import pdf_receipts_ok, verify_listing


class PartsAuditTests(unittest.TestCase):
    def listing(self, alter=None):
        calls = []
        def read(op, index, revision):
            calls.append((op, index, revision))
            start = max(0, index - 1) * 500
            rows = [dict(name=f"entry-{i:04}.txt", directory=False) for i in range(start, start+500)]
            if alter and index == 12:
                alter(rows)
            return dict(total=6000, count=12, entries=rows) if op == "folder-index" else rows
        return read, calls

    def test_exact_listing_and_revisions(self):
        read, calls = self.listing()
        self.assertTrue(verify_listing(read)["exact_sorted_names"])
        self.assertEqual(calls, [("folder-index", 0, 1)] + [("folder-page", p, p-1) for p in range(2, 13)])

    def test_no_truncated_duplicate_reordered_or_wrong_kind(self):
        for change in (lambda rows: rows.pop(), lambda rows: rows.__setitem__(-1, rows[-2]),
                       lambda rows: rows.reverse(), lambda rows: rows[-1].update(directory=True)):
            with self.subTest(change=change), self.assertRaises(ValueError):
                verify_listing(self.listing(change)[0])

    def test_session_scoped_pdf_receipts(self):
        offer = dict(session="12345678-0000-0000-0000-000000000001", generation=1, version=1, kind="pdf")
        receipts = {op: dict(session=offer["session"], generation=1, revision=2, index=6, operation=op, status="ok",
                             value=dict(status="ok", page=6, imageWidth=156, imageHeight=208))
                    for op in ("pdf-page", "pdf-thumbnail")}
        self.assertTrue(pdf_receipts_ok(offer, receipts))
        self.assertFalse(pdf_receipts_ok(None, receipts))
        receipts["pdf-thumbnail"]["value"]["imageWidth"] = 960
        self.assertFalse(pdf_receipts_ok(offer, receipts))
        receipts["pdf-thumbnail"]["value"]["imageWidth"] = 156
        receipts["pdf-page"]["generation"] += 1
        self.assertFalse(pdf_receipts_ok(offer, receipts))

    def test_report_missing_samples_are_not_zero(self):
        records = {"wide": [{"m": 0}, {}, {"m": 10}, {"m": None}, {"m": 20}]}
        values = samples(records, "wide", "m")
        self.assertEqual(cell(values), "10.0 / 20.0 (3/5)")
        self.assertEqual(cell([]), "— (0/5)")
        self.assertEqual(delta(values, [Decimal(13)]), "+3.0")


if __name__ == "__main__":
    unittest.main()
