"""41×41 双人换位对战。默认发放训练地形，并使用桌面 referee.py 的计时与判负规则。"""
import argparse
import csv
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import time

from game import Game, config_for, make_start, make_terrain
from referee import Bot, INIT_MS, MOVE_MS, MAX_ERRORS


def play(seed, seat, args, fixture=None):
    cfg = config_for()
    if fixture is None:
        spawns, dirs = make_start(seed, cfg)
    else:
        spawns = [tuple(pos) for pos in fixture['spawns']]
        dirs = fixture['directions']
        cfg['terrain'] = fixture['terrain']
    if fixture is None and args.map:
        cfg['terrain'] = args.map.read_text(encoding='utf-8-sig').splitlines()
    elif fixture is None and not args.plain:
        cfg['terrain'] = make_terrain(seed, spawns)
    game = Game(cfg, spawns, dirs)
    commands = [args.candidate if p == seat else args.baseline for p in range(2)]
    bots = []
    forfeit = [False, False]
    checkpoints = {}
    captures = [0, 0]
    head_deaths = [0, 0]
    death_reasons = [dict(cut=0, self=0, wall=0, head=0), dict(cut=0, self=0, wall=0, head=0)]
    death_turns = [[], []]
    in_territory = [0, 0]
    unique_heads = [set(), set()]
    try:
        for command in commands:
            bots.append(Bot(command))
        for p, bot in enumerate(bots):
            init = f'INIT\n41 41 600 2 {p} {MOVE_MS} {INIT_MS}\n'
            init += ''.join(f'SPAWN {i} {x} {y}\n' for i, (x,y) in enumerate(spawns))
            if not args.plain:
                init += game.terrain_text()
            bot.send(init)
        while not game.over():
            state = game.state_text(game.turn)
            sent = []
            for bot in bots:
                bot.send(state)
                sent.append(time.perf_counter())
            limit = INIT_MS if game.turn == 0 else MOVE_MS
            moves = [bot.receive(game.turn, sent[p], limit) for p, bot in enumerate(bots)]
            forfeit = [b.crashed or b.errors >= MAX_ERRORS for b in bots]
            if any(forfeit):
                break
            frame = game.step(moves)
            if fixture is not None:
                for event in frame['events']:
                    p = event['player']
                    captures[p] += event['type'] == 'capture'
                    head_deaths[p] += event.get('reason') == 'head'
                    if event['type'] == 'death':
                        death_reasons[p][event['reason']] += 1
                        death_turns[p].append(game.turn)
                for p, xy in enumerate(game.pos):
                    unique_heads[p].add(xy)
                    in_territory[p] += not game.trails[p]
                if game.turn in (100,300,500):
                    points = game.areas()
                    checkpoints[f'lead_{game.turn}'] = points[seat] - points[1-seat]
    finally:
        for bot in bots:
            bot.close()
    scores = game.areas()
    effective = [-1 if lost else score for lost, score in zip(forfeit, scores)]
    rival = 1-seat
    outcome = 'draw' if effective[seat] == effective[rival] else ('win' if effective[seat] > effective[rival] else 'loss')
    detail = {} if fixture is None else dict(map_id=fixture['id'], captures=captures[seat],
                opponent_captures=captures[rival], heads_visited=len(unique_heads[seat]),
                home_turns=in_territory[seat], head_deaths=head_deaths[seat], death_cut=death_reasons[seat]['cut'], death_self=death_reasons[seat]['self'],
                death_wall=death_reasons[seat]['wall'], death_turns=' '.join(map(str, death_turns[seat])),
                **{f'lead_{t}':checkpoints.get(f'lead_{t}', '') for t in (100,300,500)})
    if fixture is not None and fixture['id'].startswith(('final-', 'stress-')):
        detail.update(over_nominal=bots[seat].over_nominal, opponent_over_nominal=bots[rival].over_nominal,
                      opponent_timeouts=bots[rival].timeouts, opponent_max_ms=round(bots[rival].max_ms, 2))
    return dict(seed=seed, seat=seat, layout=('plain' if args.plain else str(args.map or 'symmetric')),
                turns=game.turn, result=outcome, score=scores[seat], opponent_score=scores[rival],
                kills=game.kills[seat], deaths=game.deaths[seat], timeouts=bots[seat].timeouts,
                errors=bots[seat].errors, opponent_errors=bots[rival].errors, forfeit=forfeit[seat],
                opponent_forfeit=forfeit[rival], max_ms=round(bots[seat].max_ms,2), **detail)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--candidate', nargs='+', required=True)
    parser.add_argument('--baseline', nargs='+', required=True)
    parser.add_argument('--seeds', type=int, nargs='+', required=True)
    parser.add_argument('--jobs', type=int, default=1)
    terrain = parser.add_mutually_exclusive_group()
    terrain.add_argument('--map', type=Path, help='41 行中心对称的 .3+# 地图')
    terrain.add_argument('--plain', action='store_true', help='普通地面，使用原始无地形通信协议')
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    tasks = [(s, p) for s in args.seeds for p in (0,1)]
    with ThreadPoolExecutor(max_workers=args.jobs) as pool, args.output.open('x', newline='') as fp:
        writer = None
        for row in pool.map(lambda sp: play(*sp, args), tasks):
            if writer is None:
                writer = csv.DictWriter(fp, fieldnames=row)
                writer.writeheader()
            writer.writerow(row)
            fp.flush()
            print(row['seed'], row['seat'], row['result'], row['score'], row['opponent_score'], flush=True)


if __name__ == '__main__':
    main()

