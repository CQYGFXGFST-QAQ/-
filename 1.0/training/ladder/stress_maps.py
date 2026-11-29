"""预留的 15 张连片地形图，用来检验对地图分布变化的适应性。"""
from collections import deque
import json
import random

from benchmark import HERE, digest, load_maps
from game import Game, config_for, make_start


def make_layout(seed, spawns, style):
    rng = random.Random(seed)
    for _ in range(100):
        board = ['.'] * 1681
        def place(x, y, tile):
            if not (0 <= x < 41 and 0 <= y < 41):
                return
            if any(max(abs(x - sx), abs(y - sy)) <= 2 for sx, sy in spawns):
                return
            k = 41*y + x
            if board[k] == '.':
                board[k] = board[1680-k] = tile

        for _ in range((9, 15, 5)[style]):
            x, y = rng.randrange(41), rng.randrange(41)
            dx, dy = rng.choice(((1, 0), (0, 1)))
            length = rng.randint(4, (8, 12, 6)[style])
            gap = rng.randrange(length)
            for j in range(length):
                if j != gap:
                    place(x+j*dx, y+j*dy, '#')
        for _ in range((9, 5, 12)[style]):
            x, y = rng.randrange(41), rng.randrange(41)
            for i in range(rng.randint(2, 4)):
                for j in range(rng.randint(2, 4)):
                    place(x+i, y+j, '3')
        for _ in range((6, 8, 12)[style]):
            x, y = rng.randrange(41), rng.randrange(41)
            dx, dy = rng.choice(((1, 0), (0, 1)))
            for j in range(rng.randint(2, 6)):
                place(x+j*dx, y+j*dy, '+')
        first, second = [y*41+x for x, y in spawns]
        seen = {first}
        queue = deque([first])
        while queue:
            k = queue.popleft()
            for x, y in ((k%41-1,k//41), (k%41+1,k//41), (k%41,k//41-1), (k%41,k//41+1)):
                nxt = 41*y+x
                if 0 <= x < 41 and 0 <= y < 41 and board[nxt] != '#' and nxt not in seen:
                    queue.append(nxt)
                    seen.add(nxt)
        if second in seen and len(seen) == 1681 - board.count('#'):
            return [''.join(board[k:k+41]) for k in range(0,1681,41)]
    raise ValueError('无法生成连通棋盘')


def freeze_stress():
    folder = HERE/'maps'
    manifest = folder/'stress-index.json'
    if manifest.exists():
        load_maps('stress')
        return
    master = json.loads((folder/'index.json').read_text())['master_seed']
    rng = random.Random(master ^ 0xC0111D0F)
    excluded = {m['seed'] for g in ('train','confirm','final') for m in load_maps(g)}
    fixtures = []
    while len(fixtures) < 15:
        seed = rng.randrange(1, 2_000_000_000)
        if seed in excluded:
            continue
        excluded.add(seed)
        spawns, directions = make_start(seed)
        terrain = make_layout(seed, spawns, len(fixtures)%3)
        Game(dict(config_for(),terrain=terrain), spawns, directions)
        fixtures.append(dict(id=f'stress-{len(fixtures)+1:02d}', seed=seed,
                             spawns=spawns, directions=directions, terrain=terrain))
    path = folder/'stress.json'
    with path.open('x', encoding='utf8') as fp:
        json.dump(fixtures, fp, indent=1)
    with manifest.open('x', encoding='utf8') as fp:
        json.dump(dict(master_seed=master ^ 0xC0111D0F, sha256={'stress':digest(path)}), fp, indent=2)


if __name__ == '__main__':
    freeze_stress()
