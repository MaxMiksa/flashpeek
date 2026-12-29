"""Interactive Windows only. See docs/unified-preview-v1.md before using."""
from contextlib import contextmanager
import ctypes
from datetime import datetime
import filecmp
import json
import mmap
import os
from pathlib import Path
import random
import struct
import subprocess
import time
from threading import Thread
import uuid

from PIL import ImageGrab
import psutil
from pywinauto import Desktop
import win32api
import win32con
import win32gui as gui
import win32job

from space_trace import EXE, LAB, SIZE, TAG, FIELDS, ticks, owner, select, explorer

BASE = LAB / 'v1'
OBSERVER = BASE / 'capture/BenchCapture.exe'
FILES = ('small.txt', 'code.ts', 'reading.md', 'log-32m.log', 'large.png',
         'document.pdf', 'video-4k.mp4', '03-table-03-large-many-rows.csv',
         '06-image-04-xlarge-6000x4000-entropy.jpg', '09-docx-03-large-field-report.docx',
         '10-xlsx-03-large-station-data.xlsx', '14-archive-03-large-field-bundle.tar.gz')
PEEK = 'PowerToys.Peek.UI.exe'
# Frozen matrix of unresolved Preview v1 cells. Do not re-run successful files.
RECHECK = {
    'quicklook.exe': ('reading.md', FILES[9], FILES[10]),
    'winquicklook.exe': ('log-32m.log', 'small.txt', 'document.pdf', 'reading.md', *FILES[7:]),
    'powertoys.exe': ('small.txt', 'reading.md', 'log-32m.log', 'document.pdf', *FILES[7:11]),
}
# Additional controls for delayed WebView content and embedded Office handlers.
EXTENDED = RECHECK['powertoys.exe']
FREQ = ctypes.c_longlong()
ctypes.windll.kernel32.QueryPerformanceFrequency(ctypes.byref(FREQ))


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def windows(pids):
    found = []

    def visit(h, _):
        if gui.IsWindowVisible(h) and not gui.IsIconic(h) and owner(h) in pids:
            x, y, r, b = gui.GetWindowRect(h)
            if psutil.Process(owner(h)).name().lower() == 'msedgewebview2.exe':
                return True  # Owned WebView surfaces are not separate preview windows.
            if r-x >= 100 and b-y >= 100:
                found.append(h)
        return True

    gui.EnumWindows(visit, None)
    return found


def check_focus(w):
    require(gui.GetForegroundWindow() == w.HWND and not any(
        win32api.GetAsyncKeyState(k) < 0 for k in (16, 17, 18, 32, 91, 92)),
        'Foreground changed or modifier held')


class Job:
    """A fresh Job per product. Start suspended to account for early children."""
    def __init__(self, exe, args, env):
        self.handle = win32job.CreateJobObject(None, str(uuid.uuid4()))
        self.proc = subprocess.Popen([exe, *args], cwd=exe.parent, env=env,
                                     creationflags=4 | subprocess.CREATE_NO_WINDOW)
        try:
            win32job.AssignProcessToJobObject(self.handle, int(self.proc._handle))
            tid = psutil.Process(self.proc.pid).threads()[0].id
            th = win32api.OpenThread(2, False, tid)
            try:
                require(ctypes.windll.kernel32.ResumeThread(int(th)) == 1, 'ResumeThread failed')
            finally:
                th.Close()
        except BaseException:
            self.proc.terminate()
            raise

    def ids(self):
        return win32job.QueryInformationJobObject(self.handle, 3)

    def high_water(self):
        info = win32job.QueryInformationJobObject(self.handle, 9)
        return round(info['PeakJobMemoryUsed'] / 1048576, 3)

    def memory(self):
        private = ws = count = 0
        for pid in self.ids():
            try:
                m = psutil.Process(pid).memory_info()
            except psutil.NoSuchProcess:
                continue
            private += m.private
            ws += m.rss
            count += 1
        require(count, 'Empty process tree')
        return [round(private/1048576, 3), round(ws/1048576, 3), count]

    def stop(self):
        win32job.TerminateJobObject(self.handle, 0)
        self.proc.wait(timeout=5)
        self.handle.Close()


@contextmanager
def launch(exe, args):
    watch = PEEK if exe.name.lower() == 'powertoys.exe' else exe.name
    names = {n.casefold() for n in (watch, exe.name, 'QuickLook.exe', 'WinQuickLook.exe',
                                     'SpaceProbe.exe', PEEK)}
    require(not any((p.info['name'] or '').casefold() in names
                    for p in psutil.process_iter(['name'])), 'Competing listener already active')
    tag = 'Local\\SpaceTrace' + uuid.uuid4().hex
    with mmap.mmap(-1, SIZE, tagname=tag) as trace:
        env = os.environ.copy()
        if exe == EXE:
            env['FP_TRACE_MAP'] = tag
        job = Job(exe, args, env)
        try:
            yield job, watch, trace if exe == EXE else None
        finally:
            job.stop()


def review_client(h, job):
    """Check the selected test window is unobscured before capturing its interior."""
    _, _, width, height = gui.GetClientRect(h)
    a, b = gui.ClientToScreen(h, (0, 0))
    box = a+25, b+32, a+int(width*.83), b+int(height*.78)
    allowed = set(job.ids())

    def clear():
        def belongs(point):
            child = gui.WindowFromPoint(point)
            return child and (owner(child) in allowed or gui.GetAncestor(child, 2) == h)
        return all(belongs((x, y))
                   for x in range(box[0], box[2], 48) for y in range(box[1], box[3], 48))

    if clear():
        image = ImageGrab.grab(bbox=box)
        if clear():
            return image
    return None


def trial(w, path, job, watch, trace, shot, recheck=False, extended=False):
    check_focus(w)
    require(not windows(job.ids()), 'Unexpected window')
    select(w, path)
    time.sleep(.10)
    if trace is not None:
        trace[:] = bytes(SIZE)
    timeout, reference = (8000, 4000) if recheck else (3000, 1200)
    if extended:
        if path.name == 'log-32m.log':
            timeout, reference = 19000, 15000
        elif path.name in (FILES[7], FILES[9], FILES[10]):
            timeout, reference = 10000, 6000
    observer = BASE / 'extended-capture/BenchCapture.exe' if extended else OBSERVER
    with subprocess.Popen([observer, '--watch-body', watch, str(timeout), str(reference)],
                          stdout=subprocess.PIPE, creationflags=subprocess.CREATE_NO_WINDOW) as cap:
        require(cap.stdout.readline().strip() == b'READY', 'DXGI failed')
        check_focus(w)
        measurements = []
        # A busy viewer may block key-up in its hook for hundreds of ms.
        # Release on a separate thread so the 500 ms observation can still run.
        def release():
            nonlocal up
            time.sleep(max(0, .060 - (ticks()-start)/FREQ.value))
            up = ticks()
            ctypes.windll.user32.keybd_event(32, 57, 2, TAG)

        up = None
        sender = Thread(target=release) if recheck else None
        start = ticks()
        win32api.keybd_event(32, 57, 0, TAG)
        try:
            if sender:
                sender.start()
            for target in range(0, 1501, 5):
                wait = target/1000 - (ticks()-start)/FREQ.value
                if wait > 0:
                    time.sleep(wait)
                if target == 60 and not sender:
                    up = ticks()
                    win32api.keybd_event(32, 57, 2, TAG)
                at = (ticks()-start)*1000/FREQ.value
                measurements.append([round(at, 3), *job.memory()])
        finally:
            if sender and sender.ident is not None:
                sender.join()
            if up is None:
                win32api.keybd_event(32, 57, 2, TAG)
        payload = json.loads(cap.communicate(timeout=timeout/1000+1)[0])
        payload.update(timeoutMs=timeout, referenceMs=reference)
    wins = windows(job.ids())
    payload.update(name=path.name, start=start, up=up, memory=measurements,
                   highWater=job.high_water(), title='', cls='')
    if trace is not None:
        payload['warm'] = dict(zip(FIELDS, struct.unpack('<'+'q'*len(FIELDS), trace[:])))['warm']
    if wins:
        h = wins[0]
        require(len(wins) == 1 and psutil.Process(owner(h)).name().lower() == watch.lower(),
                'Unexpected test window: '+str([(gui.GetClassName(v), psutil.Process(owner(v)).name()) for v in wins]))
        payload.update(title=gui.GetWindowText(h), cls=gui.GetClassName(h))
        if recheck and watch.lower() in ('quicklook.exe', PEEK.lower()):
            im = review_client(h, job)
        elif watch == PEEK:
            # WinUI surfaces do not support PrintWindow. Capture only the
            # test client's interior after checking its owner and foreground.
            require(gui.GetForegroundWindow() == h, 'Foreground changed before Peek review')
            x, y, right, bottom = gui.GetClientRect(h)
            a, b = gui.ClientToScreen(h, (x, y))
            im = ImageGrab.grab(bbox=(a+24, b+24, a+int(right*.85), b+int(bottom*.8)))
        else:
            im = ImageGrab.grab(window=h)
        if im is not None:
            im.thumbnail((400, 240))
            im.save(shot)
        else:
            payload['reviewBlocked'] = True
        if watch.lower() == 'winquicklook.exe':
            require(gui.GetForegroundWindow() in (w.HWND, h), 'Foreground changed before Esc')
            win32api.keybd_event(27, 1, 0, TAG)
            win32api.keybd_event(27, 1, 2, TAG)
        else:
            gui.PostMessage(h, win32con.WM_CLOSE, 0, 0)
        for _ in range(200):
            if not gui.IsWindow(h) or not gui.IsWindowVisible(h):
                break
            time.sleep(.01)
        time.sleep(.15)
        require(not windows(job.ids()), 'Preview failed to close')
    return payload


def measure(out, exe, args=(), smoke=False, recheck=False, extended=False):
    if extended:
        require(exe.name.lower() == 'powertoys.exe', 'Extended controls are for Peek only')
        recheck = True
    require(OBSERVER.is_file() and exe.is_file(), 'Missing executable')
    out.mkdir(parents=True, exist_ok=False)
    folder = BASE / 'fixtures'
    require(all((folder / n).is_file() for n in FILES), 'Missing fixture')
    ctypes.windll.user32.SetProcessDPIAware()
    previous = gui.GetForegroundWindow()
    with launch(exe, args) as (job, watch, trace), (out/'raw.jsonl').open('x', encoding='utf8') as f:
        time.sleep(5)
        require(job.proc.poll() is None, 'Listener exited')
        if not gui.IsWindow(gui.GetForegroundWindow()) and previous and gui.IsWindow(previous):
            Desktop(backend='win32').window(handle=previous).set_focus()
        for _ in range(40):
            if gui.IsWindow(gui.GetForegroundWindow()):
                break
            time.sleep(.1)
        initial = gui.GetClassName(gui.GetForegroundWindow())
        require(initial not in ('CabinetWClass', 'WorkerW', 'Progman'), 'Idle requires non-shell foreground')
        idle = []
        for _ in range(3):
            time.sleep(.25)
            idle.append(job.memory())
        meta = dict(timestamp=datetime.now().isoformat(), exe=exe.name, foreground=initial,
                    hz=win32api.EnumDisplaySettings(None, -1).DisplayFrequency,
                    idle=idle,
                    processes=[psutil.Process(i).name() for i in job.ids()])
        print(exe.name, meta, flush=True)
        (out/'meta.json').write_text(json.dumps(meta), encoding='utf8')
        require(not windows(job.ids()), 'Visible startup window: '+
                str([(gui.GetClassName(h),psutil.Process(owner(h)).name()) for h in windows(job.ids())]))
        with explorer(folder) as w:
            time.sleep(.5)
            if gui.GetForegroundWindow() != w.HWND:
                Desktop(backend='win32').window(handle=w.HWND).set_focus()
            if watch == PEEK and previous and gui.IsWindow(previous):
                # Ask Peek's foreground handler to re-evaluate a fully loaded shell view.
                select(w, folder / 'large.png')
                Desktop(backend='win32').window(handle=previous).set_focus()
                time.sleep(.3)
                Desktop(backend='win32').window(handle=w.HWND).set_focus()
            time.sleep(1)
            files = list(RECHECK[exe.name.lower()] if recheck else FILES)
            if extended:
                files = list(EXTENDED)
            rng = random.Random(175)
            for rnd in range(1 if smoke else 3):
                rng.shuffle(files)
                if extended:
                    files.sort(key=lambda n: n in (FILES[9], FILES[10]))
                for n in (['large.png', 'code.ts'] if smoke else files):
                    require(job.proc.poll() is None, 'Listener exited')
                    if gui.GetForegroundWindow() != w.HWND:
                        time.sleep(.25)
                        if extended and not gui.IsWindow(gui.GetForegroundWindow()):
                            Desktop(backend='win32').window(handle=w.HWND).set_focus()
                            time.sleep(.5)
                    rec = trial(w, folder/n, job, watch, trace, out/f'{rnd}-{n}.png', recheck, extended)
                    rec['rnd'] = rnd
                    print(json.dumps(rec, ensure_ascii=False), file=f, flush=True)
                    print(exe.name, rnd, n, rec['title'][:55], rec.get('warm'), rec['regions'],
                          len(rec['series']), rec['memory'][100], flush=True)
                    time.sleep(.65 if recheck else .25)
        meta['highWater'] = job.high_water()
        (out/'meta.json').write_text(json.dumps(meta), encoding='utf8')


if __name__ == '__main__':
    import argparse
    import shutil
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--desktop-exclusive', required=True, action='store_true')
    parser.add_argument('--exe', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--smoke', action='store_true')
    mode.add_argument('--recheck', action='store_true', help='Repeat only unresolved v1 cases with 8 s timeout')
    mode.add_argument('--extended', action='store_true', help='Run the complete follow-up Peek batch')
    opts = parser.parse_args()
    exe = opts.exe.resolve(strict=True)
    if exe != EXE and exe.name.lower() not in {'quicklook.exe', 'winquicklook.exe',
                                              'powertoys.exe'}:
        parser.error('Use the test probe or one of the benchmarked listeners.')
    if opts.recheck and exe.name.lower() not in RECHECK:
        parser.error('No pending rechecks for this product')
    folder = BASE / 'fixtures'
    folder.mkdir(parents=True, exist_ok=True)
    for name in FILES:
        target = folder / name
        source = LAB / 'fixtures' / name
        if not source.exists():
            source = LAB.parents[1] / 'test-data' / name
        if not target.exists():
            shutil.copyfile(source, target)
        else:
            require(filecmp.cmp(source, target, shallow=False), 'Fixture mismatch: '+name)
    measure(opts.output, exe, [], opts.smoke, opts.recheck, opts.extended)
