# Purpose: summarize independently captured workbench client pixels.
# Entry: py -3 -B tests/ocr_workbench/audit.py RUN_UUID
# Scope: read one complete local report, never open production windows.
# Ownership: new overview files only, no overwrites.
# Thread: serial offline review.
# Failure: report missing evidence, theme mismatches and process leaks.
import sys

sys.dont_write_bytecode = True

import json
import math
from uuid import UUID

from PIL import Image
from verify import OUT, fx, require


def stats(values):
    xs = sorted(values)
    return dict(raw_ms=values, p50=xs[math.ceil(len(xs)*.50)-1],
                p95=xs[math.ceil(len(xs)*.95)-1], maximum=max(xs),
                below20=sum(x < 20 for x in xs), within35=sum(x <= 35 for x in xs))


def summarize(out):
    raw = json.loads(fx.safe(out/'report.json').read_text(encoding='utf8'))
    require(raw['complete'], 'incomplete report')
    summary = {}
    for variant in ('enhanced', 'fallback'):
        samples = dict(choose=[], table=[], blank=[])
        details, missing_focus = {}, []
        overview = Image.new('RGB', (4*490, 4*325))
        for row, theme in enumerate(fx.THEMES):
            log = raw['sessions'][variant+'/'+theme]
            for k in ('table', 'blank'):
                trial = log[k]
                require(trial['total'] == len(trial['exits']) == 2 and
                        not trial['before_cleanup'] and not trial['active_after_cleanup']
                        and not any(trial['exits'].values()), 'process cleanup')
                require(trial['clipboard_ban'] == 6 and not trial['input'] and
                        len(trial['models']) == (8 if variant == 'enhanced' else 0), 'guards')
                for scene in ('choose', k):
                    rec = trial[scene]
                    if rec['gui']['focus'] is None:
                        missing_focus.append([theme,k,scene])
                    require(rec['hwnd'] == rec['gui']['active'] and rec['gui']['focus'] in (None,rec['hwnd'])
                            and rec['visible'] and rec['dpi'] == 120, 'window identity')
                    samples[scene].append(rec['changed_ms'])
                require(any(s[2].endswith('result.json') for s in trial[k]['events']), 'job publish')
            for col, (kind, img) in enumerate((('table','choose-final'), ('table','table-0'),
                                               ('table','table-final'), ('blank','blank-final'))):
                path = out/variant/kind/theme/(img+'.png')
                with Image.open(fx.safe(path)) as frame:
                    require(frame.size == (1225,813), 'client dimensions')
                    bg, accent = frame.getpixel((10,10)), frame.getpixel((576,98))
                    require((sum(bg) > 384) == theme.endswith('light')
                            and (accent[0] > accent[2]) == theme.startswith('clay'), 'theme pixels')
                    overview.paste(frame.resize((490,325), Image.Resampling.LANCZOS), (490*col,325*row))
            result = log['table']['independent_probe']['result']
            details[theme] = dict(bg=bg, accent=accent, checks=log['checks'],
                                  backend=result.get('backend'), blocks=len(result.get('blocks', [])),
                                  text=result.get('text'), blank=log['blank']['independent_probe']['result'])
        summary[variant] = dict(details=details, focus_unconfirmed=missing_focus,
                                observed={k:stats(v) for k,v in samples.items()})
        with (out/(variant+'.png')).open('xb') as f:
            overview.save(f, format='PNG')
    with (out/'audit.json').open('x', encoding='utf8') as f:
        json.dump(summary, f, ensure_ascii=False, indent=2)
    for variant, stats_by_case in summary.items():
        print(variant, stats_by_case['observed'])


if __name__ == '__main__':
    summarize(fx.safe(OUT/UUID(sys.argv[1]).hex))
