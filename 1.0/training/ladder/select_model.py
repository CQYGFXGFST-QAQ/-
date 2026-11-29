"""让历任优胜者在同一组对手上交叉对局，然后锁定最终测试模型。"""
import json
from datetime import datetime, timezone

from benchmark import HERE, batch, digest


def select():
    target = HERE/'selection.json'
    if target.exists():
        selection = json.loads(target.read_text())
        assert selection['source_sha256'] == digest(HERE/'models'/selection['winner']/'bot.cpp')
        return selection
    history = json.loads((HERE/'decisions.json').read_text())
    finalists = ['original'] + [r['name'] for r in history if r['promoted']]
    # ????????????????????????????????????
    table = {}
    for player in finalists:
        row = {}
        for rival in finalists:
            if rival == player:
                continue
            points = 0.0
            for group in ('train', 'confirm'):
                forward = HERE/'rounds'/f'{group}__{player}__{rival}.csv'
                reverse = HERE/'rounds'/f'{group}__{rival}__{player}.csv'
                if forward.exists():
                    points += batch(group, player, rival)['points']
                elif reverse.exists():
                    points += 30 - batch(group, rival, player)['points']
            if (forward.exists() or reverse.exists()):
                row[rival] = points
        table[player] = row
        print(player, row, flush=True)
    winner = finalists[-1]
    info = dict(winner=winner, source_sha256=digest(HERE/'models'/winner/'bot.cpp'),
                locked_utc=datetime.now(timezone.utc).isoformat(), finalists=finalists,
                rule='ladder champion; points are measured head-to-head scores out of 60',
                points=table)
    with target.open('x', encoding='utf8') as fp:
        json.dump(info, fp, indent=2)
    return info


if __name__=='__main__':
    print(select(),flush=True)
