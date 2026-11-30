"""Fixtures and isolated-only interactions for the loading evaluation."""
import itertools
import os
import time

from PIL import Image, ImageDraw

from observe_windows import client_painted, client_probe, viewer_window
from loading_parts_audit import pdf_receipts_ok, valid_offer
from run import Meter, dismiss, observe, pause


WIDE = "folder-wide-6000"
PDF = "document-24p.pdf"
HEAVY = "large.jpg"
LIGHT = "small.txt"
PAGE_COLORS = list(itertools.product((48, 128, 208), repeat=3))[:24]
PDF_ACTIONS = (
    ("rail", ("Show thumbnails", "展开缩略图"), 1),
    ("next_2", ("Next page", "下一页"), 2),
    ("next_3", ("Next page", "下一页"), 3),
    ("jump_5", ("Go to page 5", "跳到第 5 页"), 5),
    ("next_6", ("Next page", "下一页"), 6),
)


def make_fixtures(root):
    folder = root / WIDE
    folder.mkdir()
    for n in range(6000):
        file = folder / f"entry-{n:04}.txt"
        file.write_bytes(b"PREVIEW TOP-LEVEL FILE\n")
        os.utime(file, (1704067200, 1704067200))
    pages = []
    for n, color in enumerate(PAGE_COLORS, 1):
        image = Image.new("RGB", (960, 1280), color)
        pen = ImageDraw.Draw(image)
        pen.rectangle((16, 16, 944, 1264), outline="white", width=10)
        pen.text((92, 120), f"PREVIEW PDF / PAGE {n:02}", fill="white", font_size=48)
        pages.append(image)
    fixed = time.gmtime(0)
    pages[0].save(root / PDF, save_all=True, append_images=pages[1:], resolution=120,
                  quality=90, title="FlashPeek benchmark 24 pages", creationDate=fixed, modDate=fixed)


def page_pixel(hwnd, page, rail=False):
    def matches(pixel, rgb):
        return all(abs(((pixel >> (8 * i)) & 255) - v) <= 12 for i, v in enumerate(rgb))

    def probe(w, h, pixel):
        color = PAGE_COLORS[page - 1]
        if not any(matches(pixel(w * x // 100, h * y // 100), color)
                   for x in (48, 55, 64, 72) for y in (32, 42, 62)):
            return False
        if not rail:
            return True
        # The second page has a different color than the current page.
        left = (pixel(w * x // 100, y) for x in (3, 5, 7, 9)
                for y in range(60, int(h * .65), 8))
        return any(matches(value, PAGE_COLORS[1]) for value in left)

    return client_probe(hwnd, probe)


def pixel_probes():
    return {HEAVY: lambda hwnd: client_painted(hwnd, (16, 165, 138)),
            PDF: lambda hwnd: page_pixel(hwnd, 1)}


def pdf_action(desktop, window, labels):
    # UI Automation invokes controls on this exact HWND. No mouse/keyboard
    # injection or focus transfer, including for the non-adjacent jump.
    from pywinauto.uia_defines import NoPatternInterfaceError

    view = desktop.window(handle=window)
    for target in view.descendants():
        if target.element_info.name not in labels or not target.is_visible() or not target.is_enabled():
            continue
        try:
            target.iface_invoke.Invoke()
        except NoPatternInterfaceError:
            target.iface_toggle.Toggle()
        return True
    return False


def ms(seconds):
    return round(seconds * 1000, 1)


def audit_office_ui(app, meta, root, desktop):
    """Out of band: invoke the packaged controls, never synthesize input on the real desktop."""
    verified = []
    for name, controls, index in (
            ("slides.pptx", ("Next slide", "下一张幻灯片"), 2),
            ("workbook.xlsx", ("Next rows", "下一批行"), 2),
            ("document.docx", ("Next section", "下一段"), 2)):
        file = root / name
        reply = app.reply(app.issue(file=str(file)))
        if not valid_offer((reply.get("content") or {}).get("sessionParts"), "office"):
            raise ValueError(f"{name}: Office session unavailable")
        try:
            limit = time.monotonic() + 5
            while time.monotonic() < limit:
                pids = [p.pid for p, kind in app.discover()[0] if kind == "flashpeek.runner.exe"]
                hwnd = viewer_window(pids, name)
                if hwnd and pdf_action(desktop, hwnd, controls):
                    break
                time.sleep(.04)
            else:
                raise ValueError(f"{name}: control not found")
            while time.monotonic() < limit + 4:
                if app.reply(app.issue(action="inspect-office-part")).get("receipt") == index:
                    verified.append(name)
                    break
                time.sleep(.04)
            else:
                raise ValueError(f"{name}: missing part receipt after control invocation")
        finally:
            dismiss(app, meta, file, True)
            app.reset()
    return dict(type="office-ui-audit", verified=verified)


def memory(private, ws):
    return dict(private_bytes=private, working_set_bytes=ws)


class Timeline(Meter):
    def __init__(self, app):
        self.phase, self.anchor, self.points = "initial", time.perf_counter(), []
        super().__init__(app)

    def sample(self):
        result = super().sample()
        self.points.append([ms(self.sample_times[-1] - self.anchor), self.phase,
                            result[1], result[2], result[0], self.active_pids, self.unreadable_pids])
        return result


def close_curve(app, meter, file):
    meter.phase = "close"
    start = time.perf_counter()
    request = app.issue(action="close")
    hidden = zero = candidate = None
    checkpoints = {}
    elapsed = 0
    while elapsed < 10:
        tick = time.perf_counter()
        pids, private, ws = meter.sample()
        elapsed = tick - start
        if hidden is None and not viewer_window(pids, file.name):
            hidden = tick
        if not private and not ws and not meter.active_pids:
            if candidate is None:
                candidate = tick
            elif zero is None:
                zero = candidate
        else:
            candidate = None
        since_hide = tick - hidden if hidden is not None else 0
        for second in (.30, 2, 10):
            if since_hide >= second and str(second) not in checkpoints:
                checkpoints[str(second)] = dict(sampled_after_hide_ms=ms(since_hide), **memory(private, ws))
        if hidden is not None:
            elapsed = since_hide
        pause(tick)
    accepted = app.reply(request).get("result") is True
    return dict(dismiss_accepted=accepted, dismiss_title_ms=ms(hidden - start) if accepted and hidden else None,
                dismiss_resources_ms=ms(zero - start) if accepted and zero else None,
                zero_after_hide_ms=ms(zero - hidden) if accepted and zero and hidden else None,
                after_hide=checkpoints)


def pdf_scenario(app, meta, root, args, automation):
    file = root / PDF
    meter = Timeline(app)
    meter.phase = "pdf-open"
    start = time.perf_counter()
    row = observe(app, meter, meta, file, start, args, app.issue(file=str(file)))
    row["open_measurement"] = meter.result()
    if (row.get("content") or {}).get("pageCount") != 24 or row["client_pixels_ms"] is None:
        return dict(row, **meter.result(), actions=[], workflow_status="initial-pdf-unverified")
    offer = row["content"].get("sessionParts")
    if not valid_offer(offer, "pdf"):
        return dict(row, **meter.result(), actions=[], workflow_status="pdf-session-not-negotiated")
    steps = []
    try:
        for label, controls, page in PDF_ACTIONS:
            meter.phase = label
            point_start = len(meter.points)
            pids, _, _ = meter.sample()
            target = viewer_window(pids, file.name)
            if not target:
                steps.append(dict(action=label, page=page, status="window-lost"))
                break
            t0 = time.perf_counter()
            try:
                sent = pdf_action(automation, target, controls)
            except (OSError, RuntimeError) as err:
                steps.append(dict(action=label, page=page, status="uia-error", error=str(err)))
                break
            if not sent:
                steps.append(dict(action=label, page=page, status="control-not-found"))
                break
            detected = None
            while (tick := time.perf_counter()) < t0 + args.timeout:
                pids, _, _ = meter.sample()
                if viewer_window(pids, file.name) != target:
                    break
                if page_pixel(target, page, rail=label == "rail"):
                    detected = time.perf_counter()
                    break
                pause(tick)
            steps.append(dict(action=label, page=page, status="verified" if detected else "pixel-timeout",
                              client_pixels_ms=ms(detected - t0) if detected else None))
            # The counter/controls settle on the frame after the new image.
            # Preserve a fixed 100 ms inter-action cadence and keep sampling.
            if detected:
                hold = args.hold if label == PDF_ACTIONS[-1][0] else .10
                while (tick := time.perf_counter()) < detected + hold:
                    meter.sample()
                    pause(tick)
            points = meter.points[point_start:]
            steps[-1].update(peak_private_bytes=max(p[2] for p in points),
                             peak_working_set_bytes=max(p[3] for p in points))
            if not detected:
                break
        row.update(meter.result(), actions=steps,
                   workflow_status="verified" if len(steps) == len(PDF_ACTIONS) and
                   all(step["status"] == "verified" for step in steps) else "pdf-action-failed")
        # No extra queries between timed actions or during the fixed holds.
        if row["workflow_status"] == "verified":
            receipts = app.reply(app.issue(action="inspect-pdf-parts")).get("receipts", {})
            row["part_receipts"] = receipts
            if not pdf_receipts_ok(offer, receipts):
                row["workflow_status"] = "pdf-part-receipts-unverified"
    finally:
        row.update(dismiss(app, meta, file, row["title_ms"] is not None))
    return row


def recovery_scenario(app, meta, root, args):
    meter = Timeline(app)
    heavy_file, light_file = root / HEAVY, root / LIGHT
    meter.phase = "heavy"
    heavy = observe(app, meter, meta, heavy_file, time.perf_counter(), args, app.issue(file=str(heavy_file)))
    heavy_pids, heavy_private, heavy_ws = meter.sample()
    if heavy["client_pixels_ms"] is None or heavy["status"] not in ("ready", "degraded"):
        return dict(heavy, **meter.result(), workflow_status="heavy-unverified", timeline=meter.points)
    meter.phase = "light"
    dispatch = time.perf_counter()
    row = observe(app, meter, meta, light_file, dispatch, args, app.issue(file=str(light_file)))
    light_pids, light_private, light_ws = meter.sample()
    reused = bool(set(heavy_pids) & set(light_pids))
    row.update(heavy=heavy, heavy_pids=heavy_pids, light_pids=light_pids, same_runner=reused,
               heavy_hold=memory(heavy_private, heavy_ws), light_hold=memory(light_private, light_ws),
               light_dispatched_at_ms=ms(dispatch - meter.anchor))
    valid = reused and row["status"] in ("ready", "degraded") and row["client_pixels_ms"] is not None
    if row["status"] in ("ready", "degraded"):
        row.update(close_curve(app, meter, light_file))
    else:
        row.update(dismiss_accepted=False, dismiss_resources_ms=None, dismiss_title_ms=None)
    close_ok = row["dismiss_resources_ms"] is not None and row["dismiss_title_ms"] is not None
    row.update(meter.result(), timeline=meter.points, workflow_status="verified" if valid and close_ok else
               "natural-close-unverified" if valid else "light-switch-unverified")
    return row
