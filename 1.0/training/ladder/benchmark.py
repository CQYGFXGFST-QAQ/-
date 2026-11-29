"""Freeze boards, build versioned snapshots and run complete, resumable 15-map matches."""
import argparse
import csv
import hashlib
import json
import os
from pathlib import Path
import random
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from types import SimpleNamespace

HERE = Path(__file__).resolve().parent
TRAINING = HERE.parent
ROOT = TRAINING.parent
sys.path.insert(0, str(TRAINING))
from engine_matches import play
from game import Game, config_for, make_start, make_terrain

def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()

def freeze():
    (HERE/'maps').mkdir(exist_ok=True)
    manifest = HERE/'maps/index.json'
    if manifest.exists():
        for name in ('train','confirm','final'):
            load_maps(name)
        return
    master_seed = random.SystemRandom().randrange(1<<60)
    seeds = iter(random.Random(master_seed).sample(range(1, 2_000_000_000), 45))
    index = {'master_seed':master_seed,'format':1,'sha256':{}}
    for group in ('train','confirm','final'):
        maps=[]
        for k in range(1,16):
            seed=next(seeds)
            spawns,dirs=make_start(seed)
            rows=make_terrain(seed,spawns)
            Game(dict(config_for(),terrain=rows),spawns,dirs)
            maps.append(dict(id=f'{group}-{k:02d}',seed=seed,spawns=spawns,directions=dirs,terrain=rows))
        path=HERE/'maps'/f'{group}.json'
        with path.open('x',encoding='utf8') as fp:
            json.dump(maps,fp,ensure_ascii=False,indent=1)
        index['sha256'][group]=digest(path)
    with manifest.open('x',encoding='utf8') as fp:
        json.dump(index,fp,indent=2)

def load_maps(group):
    index_file = 'stress-index.json' if group == 'stress' else 'index.json'
    index=json.loads((HERE/'maps'/index_file).read_text())
    path=HERE/'maps'/f'{group}.json'
    if digest(path)!=index['sha256'][group]:
        raise ValueError(f'{group}: frozen map digest mismatch')
    maps=json.loads(path.read_text())
    if len(maps)!=15 or len({m['id'] for m in maps})!=15:
        raise ValueError('Expected 15 distinct maps')
    return maps

def build(name, source=None, baseline=False):
    folder=HERE/'models'/name
    folder.mkdir(exist_ok=True,parents=True)
    (HERE/'work').mkdir(exist_ok=True)
    cpp=folder/'bot.cpp'
    if source is not None:
        if cpp.exists() and cpp.read_text(encoding='utf8')!=source:
            raise ValueError(f'Existing snapshot differs: {name}')
        if not cpp.exists():
            cpp.write_text(source,encoding='utf8')
    exe=folder/'bot.exe'
    meta=folder/'build.json'
    if meta.exists():
        record=json.loads(meta.read_text())
        if record['source']==digest(cpp) and record['exe']==digest(exe) and record['baseline']==baseline:
            return exe
        raise ValueError(f'Immutable build changed: {folder}')
    port=TRAINING/'.build/terrain41/port.py'
    cs=HERE/'work'/f'{name}.cs'
    subprocess.run([sys.executable,str(port),str(cpp),str(cs)],check=True,capture_output=False)
    csc=Path(os.environ['SystemRoot'])/'Microsoft.NET/Framework64/v4.0.30319/csc.exe'
    args=[str(csc),'/nologo','/optimize+','/nowarn:0162,0429','/out:'+str(exe)]
    if baseline:
        args.append('/define:PAPERBOT_TRAINING_BASELINE')
    subprocess.run(args+[str(cs)],check=True)
    record=dict(source=digest(cpp),exe=digest(exe),baseline=baseline,backend='csc-net-framework',port=digest(port))
    meta.write_text(json.dumps(record,indent=2))
    return exe

def rebuild():
    """丢弃缓存，按保留的源码快照重新转译并编译全部模型（仅 Windows csc 路线）。"""
    for folder in sorted((HERE/'models').iterdir()):
        if not (folder/'bot.cpp').exists():
            continue
        meta = folder/'build.json'
        baseline = json.loads(meta.read_text()).get('baseline', False) if meta.exists() else False
        for stale in (meta, folder/'bot.exe'):
            if stale.exists():
                stale.unlink()
        build(folder.name, baseline=baseline)

def batch(group,candidate,rival,jobs=2):
    (HERE/'rounds').mkdir(exist_ok=True)
    maps=load_maps(group)
    exes=[HERE/'models'/name/'bot.exe' for name in (candidate,rival)]
    args=SimpleNamespace(candidate=[str(exes[0])],baseline=[str(exes[1])],map=None,plain=False)
    prefix=f'{group}__{candidate}__{rival}'
    path=HERE/'rounds'/(prefix+'.csv')
    metadata=HERE/'rounds'/(prefix+'.json')
    rows=[]
    if path.exists():
        with path.open(newline='') as fp: rows=list(csv.DictReader(fp))
    complete = len(rows)==30
    if not all(exe.exists() for exe in exes):
        # 被否决的挑战版本可以只保留逐局记录。记录完整时不再核对二进制哈希。
        if not (complete and metadata.exists()):
            missing=', '.join(str(exe) for exe in exes if not exe.exists())
            raise FileNotFoundError(f'缺少模型程序：{missing}。可运行 python training/ladder/benchmark.py rebuild')
        print(f'note: {path.name} 已完整，跳过缺失程序的哈希核对', file=sys.stderr)
    else:
        identity=dict(mapset=digest(HERE/'maps'/f'{group}.json'),candidate=digest(exes[0]),rival=digest(exes[1]))
        if metadata.exists():
            if json.loads(metadata.read_text())!=identity:
                # 新环境重新编译会让哈希变化。已完整的记录只汇总；不完整的记录不能混用两次编译的结果。
                if not complete:
                    raise ValueError('Match identities changed')
                print(f'note: {path.name} 已完整，程序哈希与记录不同（重新编译过），只汇总不续跑', file=sys.stderr)
        else:
            if path.exists():raise ValueError('CSV without match metadata')
            metadata.write_text(json.dumps(identity,indent=2))
    expected={(m['id'],s) for m in maps for s in (0,1)}
    done={(r['map_id'],int(r['seat'])) for r in rows}
    if len(rows)!=len(done) or not done.issubset(expected):raise ValueError('Invalid previous rows')
    tasks=[(m,s) for m,s in ((m,s) for m in maps for s in (0,1)) if (m['id'],s) not in done]
    if not all(exe.exists() for exe in exes) and tasks:
        raise FileNotFoundError('记录不完整且模型程序缺失，请先 rebuild')
    def run(task):
        m,s=task
        return play(m['seed'],s,args,m)
    if tasks:
        with ThreadPoolExecutor(max_workers=jobs) as pool,path.open('a',newline='') as fp:
            writer=None
            for row in pool.map(run,tasks):
                if writer is None:
                    writer = csv.DictWriter(fp,fieldnames=row)
                    if not rows:writer.writeheader()
                writer.writerow(row)
                fp.flush()
                rows.append(row)
    if len(rows)!=30:raise ValueError('Incomplete match')
    wins=sum(r['result']=='win' for r in rows)
    draws=sum(r['result']=='draw' for r in rows)
    return dict(w=wins,d=draws,l=30-wins-draws,points=wins+0.5*draws,
                errors=sum(int(r['errors']) for r in rows),
                forfeits=sum(str(r['forfeit']).lower()=='true' for r in rows),
                delta=sum(int(r['score'])-int(r['opponent_score']) for r in rows))

if __name__=='__main__':
    parser=argparse.ArgumentParser()
    parser.add_argument('action',choices=['init','run','rebuild'])
    parser.add_argument('group',nargs='?',choices=['train','confirm','final','stress'])
    parser.add_argument('candidate',nargs='?')
    parser.add_argument('rival',nargs='?')
    parser.add_argument('--jobs',type=int,default=2)
    args=parser.parse_args()
    if args.action=='rebuild':
        rebuild()
    elif args.action=='init':
        freeze()
        original=HERE/'models/original/bot.cpp'
        source=(original if original.exists() else ROOT/'code_match.cpp').read_text(encoding='utf8')
        build('original',source)
        build('simple',source,baseline=True)
    else:
        print(batch(args.group,args.candidate,args.rival,args.jobs),flush=True)

