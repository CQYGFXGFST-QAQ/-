"""逐个挑战上一届优胜者。每次评估均打满 15 张图的两个座位。"""
import argparse
import json
import re

from benchmark import HERE, batch, build


def replace(source, old, new):
    if source.count(old) != 1:
        raise ValueError(f'Expected one occurrence of {old[:80]!r}')
    return source.replace(old, new)


def setting(source, name, value):
    return re.subn(r'(\b(?:double|int) ' + name + r' = )[\d.]+;', rf'\g<1>{value};', source, count=1)[0]


def feature(source, name):
    if name.startswith('tune_'):
        from tuning import tune
        return tune(source, name, setting)
    if name in ('beam24','beam48','beam12','beamfar'):
        if 'void searchBeam(' not in source:
            snippet = (HERE/'beam.inc').read_text(encoding='utf8')
            source = replace(source,'void refineLoops(Choice& best)',snippet+'\nvoid refineLoops(Choice& best)')
            source = replace(source,'    refineLoops(best);','    if (ACTIVE_DUEL) searchBeam(best);\n    refineLoops(best);')
        if name == 'beamfar':
            return replace(source, '0.60 * abs(area) - 0.9 * homeTurns[step.last]', '1.10 * abs(area) - 0.15 * homeTurns[step.last]')
        return re.sub(r'BEAM_WIDTH = \d+',f'BEAM_WIDTH = {name[4:]}',source,count=1)
    if name in ('directional','resurrect'):
        if name == 'directional':
            source = replace(source,'void prepareDistances() {', (HERE/'directional.inc').read_text(encoding='utf8') + '\nvoid prepareDistances() {')
            return replace(source, '    computeThreat(player[opponent].cell, player[opponent].direction, enemyTouch);', '''    if (player[opponent].trailLength > 0) directionalThreat();
    else computeThreat(player[opponent].cell, player[opponent].direction, enemyTouch);''')
        # 出生点附近的纸带可能被突然回家的对手切到。估计它最快能撞墙的回合。
        return replace(source, '    existingTrail.clear();', '''    int revive = UNREACHABLE;
    for (int k = 0; k < CELLS; ++k) {
        if (enemyTouch[k] >= revive) continue;
        for (int d = 0; d < 4; ++d) {
            if (moves[k][d].last < 0) revive = min(revive, enemyTouch[k] + 1);
        }
    }
    for (int k = 0; k < CELLS; ++k) enemyTouch[k] = min(enemyTouch[k], revive + respawnTouch[k]);
    existingTrail.clear();''')
    if name in ('fanreturn','widefan'):
        if 'void scoreDetour(' in source:
            return replace(source, 'int goalLimit = 4;', 'int goalLimit = 8;')
        begin = source.index('    if (goal < 0) return;\n    int length = 0;')
        end = source.index('\n}', begin)
        materialize = source[begin:end].replace('    if (goal < 0) return;', '    Plan plan = prefix;')
        source = source[:begin]+source[end:]
        source = replace(source, 'void tryDetour(Plan& plan, Choice& best, int rotation)', '''// 同一个出门点可以向不同方向封口。用同一棵树给多个回家落点独立算真实收益。
void scoreDetour(const Plan& prefix, Choice& best, int cell, int goal) {
''' + materialize + '''
}
void tryDetour(Plan& plan, Choice& best, int rotation)''')
        source = replace(source, '    while (begin < end && goal < 0) {\n        int current = detourQueue', '''    int goalLimit = 4;
    int scored = 0, firstDepth = UNREACHABLE;
    while (begin < end && scored < goalLimit) {
        int current = detourQueue'''.replace('goalLimit = 4', 'goalLimit = 8' if name == 'widefan' else 'goalLimit = 4'))
        source = replace(source, '        int arrival = detourLength[current] + 1;', '''        int arrival = detourLength[current] + 1;
        if (arrival > firstDepth + 6) break;''')
        return replace(source, '            if (owner[step.last] == me) { goal = step.last; break; }\n            detourQueue', '''            if (owner[step.last] == me) {
                if (goal < 0 || abs(step.last % SIDE - goal % SIDE) + abs(step.last / SIDE - goal / SIDE) >= 3) {
                    goal = step.last;
                    firstDepth = min(firstDepth, arrival);
                    scoreDetour(plan, best, cell, goal);
                    ++scored;
                    if (scored >= goalLimit) break;
                }
                continue;
            }
            detourQueue''')
    if name in ('twist','growtwist'):
        # 第三条试探边有机会绕过一面墙，随后仍然精确搜索不碰旧带的返程。
        if 'int third = ' not in source:
            source = replace(source, '        tryDetour(plan, best, randomBelow(4));', '''        if (plan.count == 2 && i % 4 == 1) {
            int third = randomBelow(2) == 0 ? first : (first ^ 1);
            plan.legs[2] = {third, 1 + randomBelow(6)};
            plan.count = 3;
        }
        tryDetour(plan, best, randomBelow(4));''')
        if name == 'growtwist':
            source = replace(source, 'i % 4 == 1', 'i % 2 == 1')
        return source
    if name in ('fanbias','wideprefix'):
        a,b = (7,8) if name == 'fanbias' else (16,18)
        source = re.sub(r'(plan.legs\[0\] = \{first, 1 \+ randomBelow\()\d+(\)\};)',rf'\g<1>{a}\2',source)
        return re.sub(r'(plan.legs\[1\] = \{side, 1 \+ randomBelow\()\d+(\)\};)',rf'\g<1>{b}\2',source)
    if name in ('trade', 'deny'):
        if 'bool worthTrade =' not in source:
            source = replace(source, '    int cutTurn = tree[from].turns + 1;', '''    int cutTurn = tree[from].turns + 1;
    // 阵亡保留已圈领地。当敌方在外的纸带明显更长时，允许以一次互切取消其封口。
    bool worthTrade = player[opponent].trailLength >= 5 + 2 * player[me].trailLength && cutTurn <= 3;''')
            source = replace(source, 'oldTrailDeadline <= cutTurn) return;', '(oldTrailDeadline <= cutTurn && !worthTrade)) return;')
            source = replace(source, 'if (enemyTouch[k] <= cutTurn) return;', 'if (enemyTouch[k] <= cutTurn && !worthTrade) return;')
            source = replace(source, 'if (!findEscape(cell, direction, blocked, cutTurn, exposedUntil, escape, stopMs)) return;', '''if (!findEscape(cell, direction, blocked, cutTurn, exposedUntil, escape, stopMs)) {
        if (!worthTrade) return;
        escape.clear();
        value *= 0.70;
    }''')
        if name == 'deny':
            source = replace(source, '>= 5 + 2 * player[me].trailLength && cutTurn <= 3',
                             '>= 2 + player[me].trailLength && cutTurn <= 5')
        return source
    if name in ('boxvalue','boxdefend'):
        # 用敌方纸带的外接矩形估计尚未兑现的围地规模，提高拦截高价值闭环的优先级。
        if 'double deniedArea;' not in source:
            source = replace(source, 'void searchCuts(Choice& best, double stopMs)', '''void searchCuts(Choice& best, double stopMs)''')
            source = replace(source, '// 来路指令也要记录', 'double deniedArea;\n// 来路指令也要记录')
            source = replace(source, '    int start = player[me].cell;\n    // 分起手', '''    int left = SIDE, right = 0, top = SIDE, bottom = 0;
    for (int k = 0; k < CELLS; ++k) {
        if (trail[k] != opponent) continue;
        left = min(left, k % SIDE); right = max(right, k % SIDE);
        top = min(top, k / SIDE); bottom = max(bottom, k / SIDE);
    }
    deniedArea = (right - left + 1) * (bottom - top + 1);
    int start = player[me].cell;
    // 分起手''')
            source = re.sub(r'(double value = 6\.0 [^;]+);',r'\1 + 0.6 * deniedArea;',source, count=1)
        if name == 'boxdefend':
            source = replace(source, '0.6 * deniedArea', '2.0 * deniedArea')
        return source
    if name in ('shortseed','landscape'):
        # 短边能避开密集墙区；按对手的距离缩小随机采样范围。
        if 'int reach = ' not in source:
            source = replace(source, '                plan.legs[j] = {d, j + 1 == plan.count ? -1 : 1 + randomBelow(SIDE - 1)};', '''                int reach = max(3, min(SIDE - 1, enemyTouch[player[me].cell] / 2 + 2));
                plan.legs[j] = {d, j + 1 == plan.count ? -1 : 1 + randomBelow(reach)};''')
        if name == 'landscape':
            source = replace(source, 'enemyTouch[player[me].cell] / 2 + 2', 'enemyTouch[player[me].cell] / 3 + 1')
        return source
    if name in ('areaexact', 'bankable'):
        # 同一回合数下实际比分差，敌方地归己使分差增加双倍。
        return setting(source, 'enemyWeight', 2.0 if name == 'areaexact' else 7.0)
    if name in ('deepdetour','branchdetour','shortdetour'):
        count = {'deepdetour': 768, 'branchdetour': 1536, 'shortdetour': 128}[name]
        return re.sub(r'int trials = \d+;', f'int trials = {count};', source, count=1)
    if name in ('feint3', 'feint7'):
        grace = name[-1]
        if 'int chaseWindow()' in source:
            return re.sub(r'(return min\()\d+(, player\[opponent\].trailLength / 3\);)', rf'\g<1>{grace}\2', source)
        source = replace(source, 'void considerCut(', '''// 对手已经拖出长带时，可提前逼近切点。它一旦回家，下一回合重新规划。
int chaseWindow() {
    return min(GRACE, player[opponent].trailLength / 3);
}
void considerCut('''.replace('GRACE', grace))
        source = source.replace('> enemyHomeTurn ||', '> enemyHomeTurn + chaseWindow() ||')
        source = replace(source, 'if (cutTurn == enemyHomeTurn &&', 'if (chaseWindow() == 0 && cutTurn == enemyHomeTurn &&')
        return replace(source, 'double rate = value / (cutTurn +', 'double rate = value / (1.0 + 0.40 * max(0, cutTurn - enemyHomeTurn)) / (cutTurn +')
    if name in ('margin1', 'margin3', 'margin6'):
        # 保证封口后还有余裕。远处高收益和贴着敌人回家的同分路线分开计价。
        value = int(name[-1])
        needle = '    double gain = enclosedGain(loop);'
        if 'const int safeMargin =' in source:
            return re.sub(r'const int safeMargin = \d+;', f'const int safeMargin = {value};', source)
        return replace(source, needle, f'''    // 【进阶可调】封口后预留的安全回合数，能缓冲对手抢地导致的落点变化。
    const int safeMargin = {value};
    if (loop.deadline - loop.turns <= safeMargin) return loop.turns;
{needle}''')
    if name in ('patrol15', 'patrol23', 'patrol10'):
        target = int(name[6:])
        found = re.search(r'abs\(enemyTouch\[k\] - \d+\)', source)
        return replace(source, found[0], f'abs(enemyTouch[k] - {target})')
    if name in ('discipline', 'sticky', 'flexible'):
        factor = {'discipline':'1.24', 'sticky':'1.55', 'flexible':'0.97'}[name]
        return re.sub(r'considerLoop\(savedLoop, best, [0-9.]+\)', f'considerLoop(savedLoop, best, {factor})', source)
    if name == 'lastbank':
        # 只剩一次封口的时间时，优化绝对加权得分；所有路线仍需在终局前兑现。
        return replace(source, '    if (rate > best.rate) {\n        best.rate = rate;\n        best.direction = plan.', '''    if (TURNS - turnNumber <= 24) rate = bias * gain / 20.0;
    if (rate > best.rate) {
        best.rate = rate;
        best.direction = plan.''')
    if name in ('quadratic','rootrate'):
        factor = '1.0 + 0.023 * loop.turns' if name == 'quadratic' else '1.0 / (1.0 + 0.025 * loop.turns)'
        return replace(source, '(gain + bonus) / (loop.turns', f'(gain + bonus) / ({factor}) / (loop.turns')
    if name in ('safegrowth', 'territoryrate'):
        # 测试不鼓励向敌人靠拢的变种，以及把领地纵深纳入位置评估。
        factor = '-1.0' if name == 'safegrowth' else '-0.35'
        return replace(source, 'settings.positionWeight * advance', f'({factor}) * settings.positionWeight * advance')
    if name in ('staging','widestage'):
        if 'Leg legs[5]{};' in source:
            source = replace(source, 'Leg legs[5]{};', 'Leg legs[16]{};')
        if 'void searchStaging(' in source:
            return replace(source, 'int maxTravel = 8;', 'int maxTravel = 14;')
        snippet = (HERE/'staging.inc').read_text(encoding='utf8')
        if name == 'widestage':
            snippet = snippet.replace('int maxTravel = 8;', 'int maxTravel = 14;')
        source = replace(source, 'void refineLoops(Choice& best)', snippet + '\nvoid refineLoops(Choice& best)')
        return replace(source, '    refineLoops(best);', '    if (ACTIVE_DUEL) searchStaging(best);\n    refineLoops(best);')
    if name in ('risk2', 'risk5', 'risk9'):
        slack = name[4:]
        old = 'if (loop.turns > TURNS - turnNumber || loop.deadline <= loop.turns) return loop.turns;'
        if old in source:
            source = replace(source, old, '''// 【可调】riskTurns 允许把最坏情形下可能被切的圈也列入比较，单位为回合。
    // 对手下一回合已经能碰到纸带时仍然放弃；风险越高，路线估值折扣越大。
    int riskTurns = RISK;
    int exposure = max(0, loop.turns + 1 - loop.deadline);
    if (loop.turns > TURNS - turnNumber || exposure > riskTurns ||
        (exposure > 0 && loop.deadline <= 1)) return loop.turns;'''.replace('RISK', slack))
            return replace(source, '    if (rate > best.rate) {\n        best.rate = rate;\n        best.direction = plan.', '''    rate /= 1.0 + 0.15 * exposure;
    if (rate > best.rate) {
        best.rate = rate;
        best.direction = plan.''')
        return replace(source, re.search(r'int riskTurns = \d+;', source)[0], f'int riskTurns = {slack};')
    if name in ('patience', 'urgency'):
        factor = {'patience': 0.45, 'urgency': 0.17}[name]
        return replace(source, 'double value = 6.0 + 1.5 * player[opponent].trailLength;',
                       f'double value = 6.0 + 1.5 * player[opponent].trailLength + {factor} * player[opponent].trailLength * player[opponent].trailLength;')
    if name in ('openrace', 'endguard'):
        # 高分区争夺前多圈空地，后半局提高抢敌方地块的收益。
        return replace(source, '    prepareDistances();', '''    settings.enemyWeight = turnNumber < 160 ? 1.3 : (turnNumber < 410 ? 2.4 : 4.0);
    prepareDistances();''') if name == 'openrace' else replace(source, 'double bonus = ACTIVE_DUEL ?', '''// 领先的残局中向敌头靠拢，缩短对方可在无人干扰下封口的距离。
    double phaseWeight = turnNumber >= 440 && player[me].score > player[opponent].score ? 2.5 : 1.0;
    double bonus = ACTIVE_DUEL ?''').replace('settings.positionWeight * advance','phaseWeight * settings.positionWeight * advance')
    if name == 'expansion':
        # 下一个出发点周围的可争夺分数。在绘制这条路线前计算，作为轻微的前瞻。
        source = replace(source, 'void prepareRows() {', '''double frontierPotential[CELLS];
// 封口落点四周还有多少有价值的地块。每回合做一次局部卷积，各条候选共享。
void preparePotential() {
    double columns[CELLS];
    for (int y = 0; y < SIDE; ++y) {
        double value = 0;
        for (int x = 0; x < SIDE; ++x) {
            if (x == 0) {
                for (int a = 0; a <= 3; ++a) value += scoreOfCell(y * SIDE + a);
            } else {
                if (x + 3 < SIDE) value += scoreOfCell(y * SIDE + x + 3);
                if (x > 3) value -= scoreOfCell(y * SIDE + x - 4);
            }
            columns[y * SIDE + x] = value;
        }
    }
    for (int k = 0; k < CELLS; ++k) {
        double total = 0;
        for (int row = max(0, k / SIDE - 3); row <= min(SIDE - 1, k / SIDE + 3); ++row)
            total += columns[row * SIDE + k % SIDE];
        frontierPotential[k] = total;
    }
}
void prepareRows() {''')
        source = replace(source, '    prepareRows();','    prepareRows();\n    preparePotential();')
        return replace(source, 'double rate = bias * (gain + bonus)', '''bonus += max(-0.35 * gain, min(0.45 * gain, 0.35 * (frontierPotential[loop.landing] - frontierPotential[player[me].cell])));
    double rate = bias * (gain + bonus)''')
    if name in ('detour', 'widedetour'):
        if name == 'widedetour' and 'searchDetours(' in source:
            return replace(source, 'int trials = 64;', 'int trials = 256;')
        source = replace(source, 'Leg legs[5]{};', 'Leg legs[16]{};')
        snippet = (HERE / 'detours.inc').read_text(encoding='utf8')
        if name == 'widedetour':
            snippet = snippet.replace('int trials = 64;', 'int trials = 256;')
        source = replace(source, 'void refineLoops(Choice& best)', snippet + '\nvoid refineLoops(Choice& best)')
        return replace(source, '    refineLoops(best);', '    if (ACTIVE_DUEL) searchDetours(best);\n    refineLoops(best);')
    if name == 'pressure':
        # 低价值小圈时向对手方向推进，将边界作为压缩对方活动范围的出发点。
        source = setting(source, 'frontierThreshold', 3.5)
        return replace(source, '2 * outsideValue - 0.65 * abs(enemyTouch[k] - 7) - 0.45 * distance[k]',
                       'outsideValue - 1.4 * abs(enemyTouch[k] - 4) - 0.50 * distance[k]')
    if name == 'shelter':
        # 对手刚出门时也盯防敌带。行走限定在自己的领地内，每回合重新选方向。
        return replace(source, 'loopRate >= settings.frontierThreshold',
                       'loopRate >= settings.frontierThreshold + min(8.0, 0.55 * player[opponent].trailLength)')
    if name == 'fourleg':
        # 枚举短折返，在第三条边受阻之前转向与第二条边相反的方向。
        return replace(source, '                    considerLoop(plan, best);', '''                    considerLoop(plan, best);
                    if (a <= 12 && b <= 12) {
                        plan.count = 4;
                        plan.legs[3] = {side ^ 1, -1};
                        for (int c = 1; c < a; c += 2) {
                            plan.legs[2].turns = c;
                            considerLoop(plan, best);
                        }
                        plan.count = 3;
                        plan.legs[2].turns = -1;
                    }''')
    if name == 'intercept':
        # 在最后一回合踩到的格子先前没有己方纸带。分别验证即时同格或换位的撞头可能。
        insertion = '''// 对手下一条合法指令是否会与我方同格、换位，或在加速第二小步相撞。
bool possibleHeadCollision(int direction) {
    int ours = player[me].cell, theirs = player[opponent].cell;
    Move a = moves[ours][direction];
    for (int d = 0; d < 4; ++d) {
        if (d == (player[opponent].direction ^ 1)) continue;
        Move b = moves[theirs][d];
        if (b.first < 0) continue;
        if (a.first == b.first || (a.first == theirs && b.first == ours)) return true;
        if (trail[a.first] == opponent || b.last < 0) continue;
        if (a.last == b.last || (a.last == b.first && b.last == a.first)) return true;
    }
    return false;
}
'''
        source = replace(source, '// 来路指令也要记录', insertion+'// 来路指令也要记录')
        source = replace(source, 'if (enemyTouch[k] <= cutTurn) return;', '''// 最后一条指令若立即切断敌带，敌人随后无法再切这段新带。
                bool finalCut = cutTurn == 1 && action + 1 == path.size() &&
                                (trail[step.first] == opponent || trail[k] == opponent);
                if (enemyTouch[k] <= cutTurn && !finalCut) return;
                if (finalCut && possibleHeadCollision(d)) return;''')
        return source
    if name == 'anchor':
        # 同一条规划在自家内部走到边缘前也可续走，避免来回犹豫。
        return replace(source, 'savedDeaths == player[me].deaths && !existingTrail.empty();',
                       'savedDeaths == player[me].deaths;')
    if name == 'late':
        # 终局封口前，按剩余回合压低摊销成本，使来得及兑现的短圈得到优先权。
        return replace(source, '(loop.turns + settings.loopOverhead)',
                       '(loop.turns + min(settings.loopOverhead, 0.25 * (TURNS - turnNumber)))')
    if name == 'border':
        # 以边缘为墙并不能圈地。主动抢靠近棋盘中心的封口点，留给双方不同的扩张空间。
        return replace(source, 'double rate = bias * (gain + bonus)', '''int startCell = player[me].cell;
    int oldRadius = abs(startCell % SIDE - SIDE / 2) + abs(startCell / SIDE - SIDE / 2);
    int newRadius = abs(loop.landing % SIDE - SIDE / 2) + abs(loop.landing / SIDE - SIDE / 2);
    if (ACTIVE_DUEL && turnNumber < 180) bonus += max(-0.4 * gain, min(0.6 * gain, 3.0 * (oldRadius - newRadius)));
    double rate = bias * (gain + bonus)''')
    if name in PARAMETERS:
        for field, value in PARAMETERS[name].items():
            source = setting(source, field, value)
        return source
    raise ValueError(name)


PARAMETERS = {
    'invasion': {'enemyWeight': 5.0},
    'thrift': {'loopOverhead': 6.0},
    'longloop': {'loopOverhead': 42.0},
    'approach': {'positionWeight': 10.0},
    'reserve': {'positionWeight': 1.0},
}


def run(names, initial):
    champion = initial
    history_path = HERE / 'decisions.json'
    history = json.loads(history_path.read_text()) if history_path.exists() else []
    for name in names:
        existing = next((h for h in history if h['name'] == name), None)
        if existing:
            if existing['opponent'] != champion:
                raise ValueError(f'{name} already tested against {existing["opponent"]}')
            if existing['promoted']:
                champion = name
            continue
        base = (HERE/'models'/champion/'bot.cpp').read_text(encoding='utf8')
        candidate = feature(base, name)
        if candidate == base:
            raise ValueError(f'{name} leaves the policy unchanged')
        build(name, candidate)
        train = batch('train', name, champion)
        confirm = None
        if train['points'] >= 17 and not train['forfeits']:
            confirm = batch('confirm', name, champion)
        promote = bool(confirm and confirm['points'] >= 16 and
                       train['points'] + confirm['points'] >= 35 and not confirm['forfeits'])
        record = dict(name=name, opponent=champion, train=train, confirm=confirm, promoted=promote)
        history.append(record)
        history_path.write_text(json.dumps(history, indent=2))
        print(json.dumps(record), flush=True)
        if promote:
            champion = name
    print('champion', champion, flush=True)
    return champion


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--from-model', default='original')
    parser.add_argument('features', nargs='+')
    args = parser.parse_args()
    run(args.features, args.from_model)
