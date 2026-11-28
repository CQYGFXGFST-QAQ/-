"""41×41 双人圈地训练引擎。特殊地形的本地约定见根目录《圈地策略说明》。
碰撞、切带、复活和普通封口沿用桌面 game.py，每个加速小步分别结算。
"""
import random

DIRS = {'U': (0, -1), 'D': (0, 1), 'L': (-1, 0), 'R': (1, 0)}
OPPOSITE = {'U': 'D', 'D': 'U', 'L': 'R', 'R': 'L'}
DEFAULT_CONFIG = dict(width=41, height=41, max_turns=600, players=2, start_radius=2,
                      protect_radius=1, spawn_margin=4, min_spawn_dist=16)


def config_for(players=2):
    if players != 2:
        raise ValueError('当前训练赛制为双人')
    return DEFAULT_CONFIG.copy()


def make_start(seed, cfg=DEFAULT_CONFIG):
    rng = random.Random(seed)
    w, h, margin = cfg['width'], cfg['height'], cfg['spawn_margin']
    while True:
        x, y = rng.randint(margin, w - 1 - margin), rng.randint(margin, h - 1 - margin)
        other = w - 1 - x, h - 1 - y
        if abs(x - other[0]) + abs(y - other[1]) >= cfg['min_spawn_dist']:
            d = rng.choice('UDLR')
            return [(x, y), other], [d, OPPOSITE[d]]


def make_terrain(seed, spawns):
    """每次放一对中心对称格；出生的 5×5 方块留空，数量只是训练地图参数。"""
    rng = random.Random(seed ^ 0x41B07)
    size = 41 * 41
    cells = ['.'] * size
    pairs = [k for k in range(size // 2)
             if all(max(abs(k % 41 - x), abs(k // 41 - y)) > 2 for x, y in spawns)]
    rng.shuffle(pairs)
    for tile, count in [('#', 36), ('+', 24), ('3', 45)]:
        for _ in range(count):
            k = pairs.pop()
            cells[k] = cells[size - 1 - k] = tile
    return [''.join(cells[k:k + 41]) for k in range(0, size, 41)]


class Game:
    def __init__(self, cfg, spawns, dirs):
        self.cfg = cfg
        self.W, self.H, self.N = cfg['width'], cfg['height'], len(spawns)
        if (self.W, self.H, self.N, cfg['max_turns']) != (41, 41, 2, 600):
            raise ValueError('需要 41×41 双人 600 回合')
        rows = cfg.get('terrain', ['.' * self.W] * self.H)
        if len(rows) != self.H or any(len(row) != self.W for row in rows):
            raise ValueError('地形必须有 41 行，每行 41 格')
        self.terrain = ''.join(rows)
        if set(self.terrain) - set('.3+#') or self.terrain != self.terrain[::-1]:
            raise ValueError('地形必须使用 .3+#，且绕中心旋转 180 度后相同')
        self.spawns, self.init_dirs = list(spawns), list(dirs)
        self.pos, self.dir = list(spawns), list(dirs)
        self.owner = [-1] * len(self.terrain)
        self.trail = [-1] * len(self.terrain)
        self.protected = [-1] * len(self.terrain)
        self.trails = [[], []]
        self.deaths, self.kills = [0, 0], [0, 0]
        self.turn = 0
        for player, (sx, sy) in enumerate(spawns):
            if self.terrain[sy * self.W + sx] == '#':
                raise ValueError('出生点位于墙上')
            for y in range(sy - 2, sy + 3):
                for x in range(sx - 2, sx + 3):
                    k = y * self.W + x
                    if self.terrain[k] == '#':
                        if max(abs(sx-x), abs(sy-y)) <= 1:
                            raise ValueError('墙与出生保护区重叠')
                        continue
                    self.owner[k] = player
                    if max(abs(sx-x), abs(sy-y)) <= 1:
                        self.protected[k] = player

    def over(self):
        return self.turn >= self.cfg['max_turns']

    def areas(self):
        """原裁判用 areas() 排名；在地形赛中返回加权领地分。"""
        scores = [0, 0]
        for k, p in enumerate(self.owner):
            if p >= 0:
                scores[p] += 3 if self.terrain[k] == '3' else 1
        return scores

    def _enclosed(self, p):
        w, h = self.W, self.H
        outside = bytearray(w * h)
        blocked = bytearray(t == '#' or o == p or tr == p
                            for t, o, tr in zip(self.terrain, self.owner, self.trail))
        stack = []
        for k in range(w * h):
            if not blocked[k] and (k < w or k >= w*(h-1) or k % w in (0, w-1)):
                outside[k] = 1
                stack.append(k)
        while stack:
            k = stack.pop()
            for n, ok in ((k-w, k>=w), (k+w, k<w*(h-1)), (k-1, k%w>0), (k+1, k%w<w-1)):
                if ok and not blocked[n] and not outside[n]:
                    outside[n] = 1
                    stack.append(n)
        return {k for k in range(w*h) if not blocked[k] and not outside[k]}

    def _close(self, players, frame):
        # 各方先在同一快照计算，再一起执行。轨迹本身优先，共同包围的格保留原归属。
        enclosed = [self._enclosed(p) if p in players else set() for p in range(2)]
        line = {k: p for p in players for k in self.trails[p]}
        for p in players:
            gained = 0
            for k in self.trails[p] + sorted(enclosed[p] - enclosed[1-p] - line.keys()):
                if self.protected[k] in (-1,p) and self.owner[k] != p and self.terrain[k] != '#':
                    self.owner[k] = p
                    gained += 1
                    frame['owner'].append([k,p])
            for k in self.trails[p]:
                self.trail[k] = -1
            self.trails[p].clear()
            frame['trail_clear'].append(p)
            frame['events'].append(dict(type='capture', player=p, cells=gained))

    def _substep(self, active, frame, already_dead=()):
        """移动双方先同时定目标。第二小步中没加速的一方停在第一步落点，仍可被撞头。"""
        previous = [y*self.W+x for x,y in self.pos]
        target = previous.copy()
        dead = [None, None]
        for p in active:
            x, y = self.pos[p]
            dx, dy = DIRS[self.dir[p]]
            x, y = x+dx, y+dy
            if not (0 <= x < self.W and 0 <= y < self.H) or self.terrain[y*self.W+x] == '#':
                dead[p] = ('wall', None)
                target[p] = -1
            else:
                target[p] = y*self.W+x
        if not already_dead and min(target) >= 0 and (target[0] == target[1] or target == previous[::-1]):
            dead = [('head',1), ('head',0)]
        for p in sorted(active):
            if target[p] < 0:
                continue
            victim = self.trail[target[p]]
            if victim >= 0 and dead[victim] is None:
                dead[victim] = ('self' if victim == p else 'cut', p)
        for p, reason in enumerate(dead):
            if reason is None:
                continue
            for k in self.trails[p]:
                self.trail[k] = -1
            self.trails[p].clear()
            self.pos[p], self.dir[p] = self.spawns[p], self.init_dirs[p]
            self.deaths[p] += 1
            if reason[0] == 'cut':
                self.kills[reason[1]] += 1
            frame['events'].append(dict(type='death', player=p, reason=reason[0], by=reason[1]))
            frame['trail_clear'].append(p)
        closing = []
        boost = set()
        for p in sorted(active):
            if dead[p] is not None:
                continue
            k = target[p]
            self.pos[p] = k % self.W, k // self.W
            if self.terrain[k] == '+':
                boost.add(p)
            if self.owner[k] == p:
                if self.trails[p]:
                    closing.append(p)
            else:
                self.trails[p].append(k)
                self.trail[k] = p
                frame['trail_add'].append([p,k])
        if closing:
            self._close(closing, frame)
        return boost, [p for p, reason in enumerate(dead) if reason is not None]

    def step(self, moves):
        for p, direction in enumerate(moves):
            if direction in DIRS and direction != OPPOSITE[self.dir[p]]:
                self.dir[p] = direction
        frame = dict(events=[], owner=[], trail_clear=[], trail_add=[])
        boosted, dead = self._substep({0, 1}, frame)
        if boosted:
            self._substep(boosted, frame, dead)
        self.turn += 1
        frame['pos'] = [[x,y,d] for (x,y),d in zip(self.pos, self.dir)]
        return frame

    def terrain_text(self):
        rows = [self.terrain[k:k+self.W] for k in range(0,len(self.terrain),self.W)]
        return 'TERRAIN\n' + '\n'.join(rows) + '\n'

    def state_text(self, turn):
        lines = [f'TURN {turn}']
        scores = self.areas()
        for p in range(2):
            x,y = self.pos[p]
            lines.append(f'P {p} {x} {y} {self.dir[p]} {len(self.trails[p])} {scores[p]} {self.deaths[p]}')
        for label, board in [('OWNER',self.owner), ('TRAIL',self.trail)]:
            lines.append(label)
            data = ''.join('.01'[v+1] for v in board)
            lines.extend(data[k:k+self.W] for k in range(0,len(data),self.W))
        lines.append('END')
        return '\n'.join(lines) + '\n'

