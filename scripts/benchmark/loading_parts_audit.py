"""Out-of-band protocol checks: no disk probes on a timed UI action."""
import json
import re
import time
from pathlib import Path


def valid_offer(value, kind):
    return (isinstance(value, dict) and value.get("kind") == kind and
            type(value.get("version")) is int and value["version"] == 1 and
            type(value.get("generation")) is int and value["generation"] == 1 and
            isinstance(value.get("session"), str) and
            re.fullmatch(r"[a-f0-9]{8}-(?:[a-f0-9]{4}-){3}[a-f0-9]{12}", value["session"]) is not None)


def pdf_receipts_ok(offer, receipts):
    if not valid_offer(offer, "pdf") or not isinstance(receipts, dict):
        return False
    for op in ("pdf-page", "pdf-thumbnail"):
        r = receipts.get(op)
        if not isinstance(r, dict) or r.get("session") != offer["session"] or r.get("generation") != offer["generation"]:
            return False
        if r.get("operation") != op or not isinstance(r.get("revision"), int) or r["revision"] < 1:
            return False
        v = r.get("value")
        if r.get("status") != "ok" or not isinstance(v, dict) or v.get("status") not in (None, "ok"):
            return False
        if r.get("index") != v.get("page") or (op == "pdf-page" and r["index"] != 6):
            return False
        if op == "pdf-thumbnail" and not (0 < v.get("imageWidth", 0) <= 176 and 0 < v.get("imageHeight", 0) <= 208):
            return False
    return True


def request_part(directory, offer, op, index, revision):
    envelope = dict(session=offer["session"], generation=offer["generation"], operation=op, revision=revision, index=index)
    tmp = directory / ("part-" + op + ".tmp")
    with tmp.open("x", encoding="utf-8") as f:
        json.dump(envelope, f)
    tmp.rename(directory / ("part-" + op + ".json"))
    reply = directory / ("part-" + op + "-result.json")
    deadline = time.monotonic() + 15
    while time.monotonic() < deadline:
        try:
            with reply.open("rb") as stream:
                raw = stream.read(768 * 1024 + 1)
        except (FileNotFoundError, PermissionError):
            time.sleep(.025)
            continue
        if len(raw) > 768 * 1024:
            raise ValueError("Oversize folder reply")
        result = json.loads(raw)
        if all(result.get(k) == v for k, v in envelope.items()):
            if result.get("status") != "ok":
                raise ValueError(f"{op}/{index}: {result.get('status')}")
            return result["value"]
        time.sleep(.025)
    raise TimeoutError(f"No matching {op}/{index} revision {revision} reply")


def verify_listing(get_part):
    index = get_part("folder-index", 0, 1)
    if index["total"] != 6000 or index["count"] != 12:
        raise ValueError("Expected 6000 indexed top-level entries in 12 pages")
    for page in range(1, 13):
        rows = index["entries"] if page == 1 else get_part("folder-page", page, page - 1)
        expected = [f"entry-{i:04}.txt" for i in range(500 * (page - 1), 500 * page)]
        if ([row["name"] for row in rows] != expected or
                not all(row["directory"] is False for row in rows)):
            raise ValueError(f"Incorrect sorted top-level entries on page {page}")
    return dict(total=6000, pages=12, exact_sorted_names=True)


def audit_folder(app, bench):
    directory = Path(app.reply(app.issue(action="begin-folder-audit"))["auditRequest"]).resolve().parent
    expected = bench / "folder-audit/dev.flashpeek.windows/requests/windows/v2/sessions"
    if directory.parent != expected.resolve():
        raise ValueError("Unexpected isolated audit directory")
    payload = json.loads((directory / "request.previewreq").read_text(encoding="utf-8-sig"))
    offer = payload.get("sessionParts")
    if not valid_offer(offer, "folder") or offer["session"] != directory.name:
        raise ValueError("Audit session was not negotiated")
    listing = verify_listing(lambda op, i, rev: request_part(directory, offer, op, i, rev))
    return dict(type="folder-audit", verified=True, session=offer["session"], **listing)
