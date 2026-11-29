"""比较搜索方法，然后联合搜索四个估值参数。连续一整轮没有晋级即可收敛。"""
import argparse
import json
from time import monotonic

from iterate import HERE, run


def refine(minutes):
    history = json.loads((HERE/'decisions.json').read_text())
    prior = next(r for r in history if r['name']=='boxdefend')
    initial = prior['name'] if prior['promoted'] else prior['opponent']
    deadline = monotonic() + minutes*60
    champion = run(['beam24','beam48','beam12','beamfar','directional','resurrect'], initial)
    coarse = [f'tune_coarse_{i:03}' for i in range(1,33)]
    champion = run(coarse, champion)
    stagnant = 0
    for i in range(1,145):
        if monotonic() >= deadline:
            break
        previous = champion
        champion = run([f'tune_fine_{i:03}'],champion)
        stagnant = stagnant + 1 if previous == champion else 0
        if stagnant >= 24:
            break
    print('search complete',champion,flush=True)


if __name__=='__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--minutes',type=float,default=250)
    refine(parser.parse_args().minutes)
