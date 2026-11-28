"""特殊地形的规则回归。运行 python -m unittest discover -s training。"""
import unittest
from game import Game, config_for, make_start, make_terrain


def position(tiles=()):
    cells = ['.'] * (41 * 41)
    for x, y, symbol in tiles:
        cells[y*41+x] = cells[(40-y)*41+40-x] = symbol
    cfg = config_for()
    cfg['terrain'] = [''.join(cells[k:k+41]) for k in range(0, len(cells), 41)]
    return Game(cfg, [(5,5),(35,35)], ['R','L'])


class TerrainRules(unittest.TestCase):
    def test_generated_maps(self):
        for seed in range(40):
            spawns, directions = make_start(seed)
            rows = make_terrain(seed, spawns)
            text = ''.join(rows)
            self.assertEqual(text, text[::-1])
            self.assertEqual(set(text), set('.3+#'))
            self.assertEqual(Game(dict(config_for(), terrain=rows), spawns, directions).areas(), [25,25])

    def test_three_points_on_closure_and_protection(self):
        g = position([(9,5,'3')])
        high = 5*41+9
        saved = g.protected.index(1)
        g.trail[high] = g.trail[saved] = 0
        g.trails[0] = [high,saved]
        before = g.areas()
        g._close([0], dict(owner=[],events=[],trail_clear=[]))
        self.assertEqual(g.areas(), [before[0]+3,before[1]])
        self.assertEqual(g.owner[saved],1)

    def test_boost_happens_once(self):
        g = position([(10,10,'+'),(11,10,'+')])
        g.pos[0] = (9,10)
        g.step(['R','L'])
        self.assertEqual((g.pos[0],g.turn), ((11,10),1))
        self.assertEqual(g.trails[0], [10*41+10,10*41+11])

    def test_boost_into_wall_clears_trail(self):
        g = position([(10,10,'+'),(11,10,'#')])
        g.pos[0] = (9,10)
        frame = g.step(['R','L'])
        self.assertEqual((g.pos[0],g.deaths[0],g.trails[0]), (g.spawns[0],1,[]))
        self.assertEqual(g.owner[10*41+11],-1)
        self.assertTrue(any(e.get('reason')=='wall' for e in frame['events']))

    def test_second_step_hits_stationary_survivor(self):
        g = position([(10,10,'+')])
        g.pos = [(9,10),(11,9)]
        g.step(['R','D'])
        self.assertEqual(g.deaths,[1,1])

    def test_cut_on_intermediate_tile(self):
        g = position([(10,10,'+')])
        g.pos[0] = (9,10)
        k = 10*41+10
        g.trail[k] = 1
        g.trails[1] = [k]
        g.step(['R','L'])
        self.assertEqual((g.kills[0],g.pos[0]),(1,(11,10)))

    def test_close_on_first_step_then_depart_again(self):
        g = position([(10,10,'+')])
        g.pos[0] = (9,10)
        k = 10*41+9
        g.owner[k+1] = g.trail[k] = 0
        g.trails[0] = [k]
        g.step(['R','L'])
        self.assertEqual(g.owner[k],0)
        self.assertEqual(g.trails[0],[k+2])

    def test_wall_is_barrier_and_never_owned(self):
        g = position([(12,11,'#'),(11,11,'3')])
        for x,y in [(10,11),(11,10),(11,12)]:
            g.owner[y*41+x] = 0
        before = g.areas()[0]
        g._close([0],dict(owner=[],events=[],trail_clear=[]))
        self.assertEqual((g.owner[11*41+12],g.areas()[0]-before),(-1,3))

    def test_reject_asymmetric_custom_map(self):
        rows = ['.'*41]*41
        rows[0] = '#'+'.'*40
        with self.assertRaises(ValueError):
            Game(dict(config_for(),terrain=rows), [(5,5),(35,35)], ['R','L'])


if __name__ == '__main__':
    unittest.main()

