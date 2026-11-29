"""按地图先配对座位，再统计胜负与响应时间。"""
import argparse
import csv
from collections import Counter, defaultdict
from pathlib import Path

from benchmark import HERE, load_maps


def summarize(path):
    group, _, _ = path.stem.split('__')
    maps = {m['id']: m['seed'] for m in load_maps(group)}
    with path.open(newline='') as fp:
        rows = list(csv.DictReader(fp))
    expected = {(m, s) for m in maps for s in (0, 1)}
    if {(r['map_id'],int(r['seat'])) for r in rows} != expected or len(rows) != 30:
        raise ValueError(f'{path.name} 缺少换位对局')
    if any(int(r['seed']) != maps[r['map_id']] for r in rows):
        raise ValueError(f'{path.name} 地图种子不符')
    outcomes = Counter(r['result'] for r in rows)
    paired = defaultdict(float)
    for r in rows:
        paired[r['map_id']] += {'win':1,'draw':0.5,'loss':0}[r['result']]
    return dict(w=outcomes['win'],d=outcomes['draw'],l=outcomes['loss'],
                mw=sum(v>1 for v in paired.values()),md=sum(v==1 for v in paired.values()),
                ml=sum(v<1 for v in paired.values()), errors=sum(int(r['errors']) for r in rows),
                opponent_errors=sum(int(r['opponent_errors']) for r in rows),
                timeouts=sum(int(r['timeouts']) for r in rows),
                forfeits=sum(r['forfeit']=='True' for r in rows),
                completed=sum(int(r['turns'])==600 for r in rows),
                max_ms=max(float(r['max_ms']) for r in rows),
                over_nominal=sum(int(r.get('over_nominal',0)) for r in rows),
                score_diff=sum(int(r['score'])-int(r['opponent_score']) for r in rows),
                deaths=sum(int(r['deaths']) for r in rows),kills=sum(int(r['kills']) for r in rows))


if __name__ == '__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('pattern',nargs='?',default='*.csv')
    args=parser.parse_args()
    for path in sorted((HERE/'rounds').glob(args.pattern)):
        print(path.stem, summarize(path))
