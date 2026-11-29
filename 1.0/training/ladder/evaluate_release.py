"""锁定冠军后才运行终测和连片地形测试，结果不再反馈给参数搜索。"""
import json

from benchmark import HERE, batch, digest
from publish import release
from select_model import select
from standings import summarize


def evaluate():
    selection = select()
    winner = selection['winner']
    name = release(winner)
    history = json.loads((HERE/'decisions.json').read_text())
    previous = next((r['opponent'] for r in history if r['name']==winner),'widedetour')
    opponents = list(dict.fromkeys(['original', previous]))
    if winner=='original':
        opponents.remove('original')
    results = []
    for group in ('final', 'stress'):
        for rival in opponents:
            batch(group,name,rival)
            path = HERE/'rounds'/f'{group}__{name}__{rival}.csv'
            results.append(dict(group=group,rival=rival,csv=path.name,**summarize(path)))
            print(results[-1],flush=True)
    records = dict(winner=winner,release=name,release_source=digest(HERE/'models'/name/'bot.cpp'),
                   release_exe=digest(HERE/'models'/name/'bot.exe'),results=results)
    (HERE/'evaluation.json').write_text(json.dumps(records,indent=2))
    return records


if __name__=='__main__':
    evaluate()
