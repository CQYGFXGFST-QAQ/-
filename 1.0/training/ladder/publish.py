"""把锁定版本的参数集中到中文调参区，生成比赛单文件并同步本地对战程序。"""
import json
import re
import shutil

from benchmark import HERE, ROOT, TRAINING, build, digest


def annotated(source):
    begin = source.index('// 【调参入口】')
    end = source.index('} settings;',begin)
    fields = re.findall(r'^    (double|int) (\w+) = ([\d.]+);', source[begin:end], re.M)
    notes = {
        'timeFraction': '搜索使用裁判单步时限的比例，取 0 到 1 之间。50 ms 时限乘该值就是搜索预算。调低会给读盘、输出与系统调度留出更多时间。',
        'enemyWeight': '同等地形下，敌方地相对中立地的估值倍数。敌方三分格的候选收益为 3 乘此数。调高更重视抢地，取 2 对应一次易手造成的实际分差变化。',
        'loopOverhead': '比较路线时给耗时额外加上的回合数，建议非负。调高更鼓励大圈，调低更偏向短圈。它也会改变圈地和切带的相对吸引力。',
        'positionWeight': '封口点每靠近对手一回合的估值奖励。取 0 只按圈地收益计这一项。调高会鼓励往对手方向收线，最终奖励受预计圈地收益封顶。',
        'frontierThreshold': '本地圈地评分低于这个门槛时，才考虑从己方领地内部走向另一处边界。调高更容易换边，取 0 关闭主动换边。',
        'cutTargets': '每个起手方向最多检查的敌带候选数。取 0 关闭主动切带搜索；从 8 增至 12 可多看切点，受本阶段时间预算限制。',
        'randomTrials': '每回合随机微调折线路线的尝试上限。取 0 关闭最后的随机细化，规则形状枚举仍会运行。可减半比较有效收益及耗时。',
        'detourTrials': '每回合尝试多少种出门路线，再按实际地形寻找最短的绕墙回程。取 0 关闭绕墙搜索。可从默认值减半做换位对照，增加次数也受时间预算限制。'
    }
    if 'void searchDetours(' in source:
        count = re.search(r'int trials = (\d+);', source)[1]
        fields.append(('int','detourTrials',count))
        source = source.replace(f'int trials = {count};','int trials = settings.detourTrials;',1)
    lines = ['// 【调参入口】修改下面的默认值后重新编译。一次改一项，用相同的地图交换出生位对照。','struct Settings {']
    for typ, name, value in fields:
        lines.extend([f'    // 【可调】{notes[name]}',f'    {typ} {name} = {value};',''])
    annotated_source = source[:begin] + '\n'.join(lines) + source[end:]
    if 'constexpr int BEAM_WIDTH' in annotated_source:
        annotated_source = annotated_source.replace('constexpr int BEAM_WIDTH',
            '// 【进阶可调】BEAM_WIDTH 是每层保留的路线数，BEAM_DEPTH 是最多向前看的回合数。\n'
            '// 调大能保留更多选择，也会增加耗时和固定数组大小。可单独用宽度 12、24、48 换位对照。\n'
            '// BEAM_POOL 根据宽度和深度自动计算所需空间。两个可调值都应为正整数。\nconstexpr int BEAM_WIDTH',1)
    return annotated_source


def release(winner):
    source = (HERE/'models'/winner/'bot.cpp').read_text(encoding='utf8')
    official = annotated(source)
    name = 'release_'+winner
    exe = build(name, official)
    baseline = build('baseline_'+winner, official, baseline=True)
    path = ROOT/'code_match.cpp'
    path.write_text(official,encoding='utf8')
    assert digest(path) == digest(HERE/'models'/name/'bot.cpp')
    shutil.copyfile(exe, TRAINING/'local_match.exe')
    shutil.copyfile(baseline, TRAINING/'local_baseline.exe')
    return name


if __name__=='__main__':
    selection = json.loads((HERE/'selection.json').read_text())
    print(release(selection['winner']))
