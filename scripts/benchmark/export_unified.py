"""Export reviewed v1 DXGI trials. Only the public allowlist can reach README charts."""
from collections import Counter
import csv
import json
from pathlib import Path
from statistics import median

ROOT = Path(__file__).resolve().parents[2]
BASE = ROOT / 'dist/space-trace/v1/baseline'
PUBLIC = ROOT / 'docs/benchmarks/preview-v1'
APPS = {
    'f': ('FlashPeek', 'native:e21b4e9 Smart probe'),
    'k': ('QuickLook', '4.5.0 portable'),
    'w': ('WinQuickLook', '3.11.11 local build'),
    'p': ('PowerToys Peek', '0.97.2'),
}
ALLOW = {'FlashPeek', 'QuickLook', 'WinQuickLook', 'PowerToys Peek'}
METRICS = ['first_ms', 'body_ms', 'private_mib', 'ws_mib', 'peak_mib']
HEADER = ['app', 'version', 'file', 'n', *METRICS, 'status', 'body_n']
EXTRA = ['sample_ms', 'max_gap_ms', 'job_high_mib', 'regions', 'frames', 'hold_ms']


def emit(path, fields, rows):
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open('w', encoding='utf-8-sig', newline='') as f:
        writer = csv.DictWriter(f, fieldnames=fields, lineterminator='\n')
        writer.writeheader()
        writer.writerows(rows)


def score(r, review):
    t0 = r['start']
    def ms(t):
        return round((t-t0)*1000/r['qpcFreqHz'], 4) if t and t >= t0 else None

    samples = r['memory']
    at, priv, ws, _ = samples[100]
    series = r['series']
    result = dict(sample_ms=at, max_gap_ms=round(max(b[0]-a[0] for a,b in zip(samples,samples[1:])),3),
                  job_high_mib=r['highWater'], regions=r['regions'], frames=len(series),
                  hold_ms=ms(r['up']), private_mib=priv if 500 <= at <= 510 else None,
                  ws_mib=ws if 500 <= at <= 510 else None, peak_mib=max(x[1] for x in samples))
    status = review
    if not r['cls']:
        status = 'no-window'
    elif not r.get('warm', True):
        status = 'not-warm'
    elif not review:
        raise ValueError(f"Review missing: {r['name']}")
    elif review in ('ok', 'video', 'source', 'verified-file', 'video-file'):
        result['first_ms'] = ms(r['firstNonBlankPresentQpc'])
        if review in ('ok', 'verified-file'):
            # Require the start of the last sustained run, not the reference itself.
            start_idx = 1 + max((i for i, (_,v,_) in enumerate(series) if v < 900), default=-1)
            if start_idx + 1 < len(series) and series[-1][0] > series[start_idx][0]:
                result['body_ms'] = ms(series[start_idx][0])
            else:
                status = 'unconfirmed'
    result['status'] = status
    return result


def export():
    review = json.loads((BASE/'review.json').read_text(encoding='utf8'))
    attempts, summary = [], []
    files = sorted(review['f'])
    if len(files) != 12:
        raise ValueError('Expected the 12 v1 fixtures')
    expected = {(name,i) for name in files for i in range(3)}
    order = None
    for key, (app, version) in APPS.items():
        d = BASE/key
        meta = json.loads((d/'meta.json').read_text(encoding='utf8'))
        raw = [json.loads(x) for x in (d/'raw.jsonl').read_text(encoding='utf8').splitlines()]
        batch = [(r['name'], r['rnd']) for r in raw]
        if len(batch) != 36 or set(batch) != expected or (order is not None and batch != order):
            raise ValueError(f'Incomplete or reordered trial sequence: {app}')
        order = batch
        if meta['hz'] != 100 or len(meta['idle']) != 3 or any(len(r['memory']) != 301 for r in raw):
            raise ValueError(f'Invalid v1 sampling conditions: {app}')
        if key == 'f' and not all(r.get('warm') == 1 for r in raw):
            raise ValueError('FlashPeek must run in prewarmed Smart mode')
        base = dict(app=app, version=version)
        for i, (priv, ws, _) in enumerate(meta['idle']):
            attempts.append(dict(**base, file='idle', n=i+1, private_mib=priv, ws_mib=ws, status='idle'))
        summary.append(dict(**base, file='idle', n=3, status='idle',
                            private_mib=median(m[0] for m in meta['idle']),
                            ws_mib=median(m[1] for m in meta['idle'])))
        for r in raw:
            verdict = review[key][r['name']]
            if isinstance(verdict, list):
                verdict = verdict[r['rnd']]
            if verdict in ('ok','source','video','verified-file','video-file'):
                if r['cls'] and r['name'].casefold() not in r['title'].casefold():
                    raise ValueError(f'File title mismatch: {key}, {r["name"]}')
            attempts.append(dict(**base, file=r['name'], n=r['rnd']+1, **score(r,verdict)))
        for n in files:
            values = [a for a in attempts if a['app']==app and a['file']==n]
            row = dict(**base, file=n, n=len(values), body_n=sum(bool(x.get('body_ms')) for x in values),
                       status=';'.join(f'{s}:{v}' for s,v in sorted(Counter(x['status'] for x in values).items())))
            for metric in METRICS:
                nums = [x[metric] for x in values if x.get(metric) is not None and
                        x['status'] in ('ok','video','unconfirmed','source','verified-file','video-file')]
                if len(nums) >= 2:
                    row[metric] = round(median(nums), 3 if metric.endswith('mib') else 2)
            summary.append(row)
        print(app, 'job high water:', meta['highWater'], 'MiB')
    for records, cols, name in [(attempts,HEADER+EXTRA,'trials.csv'),(summary,HEADER,'public.csv')]:
        emit(PUBLIC/name,cols,[a for a in records if a['app'] in ALLOW])


if __name__ == '__main__':
    export()
