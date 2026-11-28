"""Run the fixed-work duel experiment with clang-tidy or a native replay binary."""
import argparse
import csv
import re
import subprocess
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
TRAIN = [(11, 9, 0, 11), (12, 8, 1, 21), (13, 10, 0, 33)]
HOLDOUT = [(10, 10, 1, 47), (14, 9, 0, 59), (15, 8, 1, 71)]
NAMES = {1: 'margin1', 2: 'overhead3', 3: 'cuts_on', 4: 'cuts_off'}
parser = argparse.ArgumentParser()
backend = parser.add_mutually_exclusive_group(required=True)
backend.add_argument('--clang-tidy')
backend.add_argument('--native', help='Path to the compiled replay driver')
parser.add_argument('--jobs', type=int, default=3)
experiment = parser.add_mutually_exclusive_group()
experiment.add_argument('--long-duels', action='store_true',
    help='Run the 80-turn overhead comparison on fresh square and wide maps')
experiment.add_argument('--wide-holdout', action='store_true',
    help='Retest overhead 3 on two unseen wide maps with 120 turns and 192 trials per move')
args = parser.parse_args()

def run(spec):
    split, variant, (w, h, layout, seed), side, turns, trials = spec
    values = [w, h, layout, side, seed, turns, trials, variant]
    if args.native:
        call = subprocess.run([args.native, *map(str, values)], capture_output=True, text=True, check=True)
        result = int(call.stdout)
    else:
        flags = ['-D%s=%d' % (k, v) for k, v in zip(
            ['WIDTH','HEIGHT','LAYOUT','SIDE_ID','SEED','TURNS','TRIALS','VARIANT'], values)]
        call = subprocess.run([args.clang_tidy, str(HERE/'evaluate.cpp'),
            '-checks=-*,bugprone-integer-division','--','-std=c++20','-DPAPERBOT_FRONTEND',
            '-fconstexpr-steps=500000000', *flags], capture_output=True, text=True, errors='replace')
        log = call.stdout + call.stderr
        # The compiler evaluates the complete match and prints its unsigned score as a template argument.
        seen = re.search(r"error: implicit instantiation of undefined template 'MatchReport<(\d+)(?:ULL)?>'",log)
        if call.returncode != 1 or not seen or log.count('error:') != 1:
            raise RuntimeError(log)
        result = int(seen[1])
    raw=result.to_bytes(8 if variant>=3 else 6, 'big')
    area0,area1,d0,d1,c0,c1=raw[:6]
    areas, deaths, closures = (area0,area1), (d0,d1), (c0,c1)
    rec = dict(split=split,variant=NAMES[variant],width=w,height=h,layout=layout,seed=seed,
        side=side,turns=turns,trials=trials,area=areas[side],opponent_area=areas[1-side],
        deaths=deaths[side],opponent_deaths=deaths[1-side],
        closures=closures[side],opponent_closures=closures[1-side])
    if variant>=3:
        rec.update(cuts=raw[6+side],opponent_cuts=raw[7-side])
    return rec

def games(split,variants,maps,turns=40,trials=48):
    tasks=[(split,v,m,s,turns,trials) for v in variants for m in maps for s in (0,1)]
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        return list(pool.map(run,tasks))

def rank(rows):
    diff=[r['area']-r['opponent_area'] for r in rows]
    return sum(1 if v>0 else -1 if v<0 else 0 for v in diff),sum(diff)

if args.long_duels or args.wide_holdout:
    if args.wide_holdout:
        sizes = [(19, 8), (21, 10)]
        seeds = (307, 431)
        turns, trials, filename = 120, 192, 'wide_holdout.csv'
    else:
        sizes = [(18, 8), (12, 12), (20, 9), (13, 13)]
        seeds = (107, 223)
        turns, trials, filename = 80, 96, 'long_duels.csv'
    rows = []
    for w, h in sizes:
        maps = [(w, h, layout, seed) for layout in (0, 1) for seed in seeds]
        split = 'square' if w == h else 'wide'
        batch = games(split, [2], maps, turns=turns, trials=trials)
        rows.extend(batch)
        print(f'{w}x{h}: net wins, total area difference = {rank(batch)}', flush=True)
    with (HERE/filename).open('w', newline='', encoding='utf-8') as fp:
        writer = csv.DictWriter(fp, fieldnames=rows[0].keys())
        writer.writeheader()
        writer.writerows(rows)
    raise SystemExit(0)

rows=games('train',[1,2],TRAIN)
selected=max((1,2),key=lambda v: rank([r for r in rows if r['variant']==NAMES[v]]))
print('Training finished. Selected candidate:',NAMES[selected],flush=True)
rows+=games('holdout',[selected],HOLDOUT)
with (HERE/'results.csv').open('w',newline='',encoding='utf-8') as fp:
    w=csv.DictWriter(fp,fieldnames=rows[0].keys())
    w.writeheader()
    w.writerows(rows)
for split in ('train','holdout'):
    for name in NAMES.values():
        batch=[r for r in rows if r['split']==split and r['variant']==name]
        if batch:
            print(split,name,rank(batch),[(r['area'],r['opponent_area']) for r in batch])


raid_rows=games('raider',[3,4],[(14,9,0,81),(15,10,1,91)],turns=60)
with (HERE/'tactics.csv').open('w',newline='',encoding='utf-8') as fp:
    writer=csv.DictWriter(fp,fieldnames=raid_rows[0].keys())
    writer.writeheader()
    writer.writerows(raid_rows)
for variant in ('cuts_on','cuts_off'):
    batch=[r for r in raid_rows if r['variant']==variant]
    print(variant,'cuts',sum(r['cuts'] for r in batch),'deaths',sum(r['deaths'] for r in batch),
        'areas',[(r['area'],r['opponent_area']) for r in batch])
