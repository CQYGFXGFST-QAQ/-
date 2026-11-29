"""把已锁定模型的参数、晋级记录和配对实测填入已有的策略说明。"""
import json
import re

from benchmark import HERE, ROOT
from standings import summarize


def report():
    selection = json.loads((HERE/'selection.json').read_text())
    release = json.loads((HERE/'evaluation.json').read_text())
    history = json.loads((HERE/'decisions.json').read_text())
    source = (ROOT/'code_match.cpp').read_text(encoding='utf8')
    params = dict(re.findall(r'^    (?:int|double) (\w+) = ([\d.]+);',
                             source[source.index('struct Settings'):source.index('} settings;')], re.M))
    winner = release['winner']
    promoted = [r for r in history if r['promoted']]
    summaries = [summarize(path) for path in (HERE/'rounds').glob('*.csv')]
    rows = [
        '## 本次选中的比赛版本',
        '',
        f'比赛入口 `code_match.cpp` 使用 `{winner}` 的策略。共评估 {len(history)} 个挑战版本，'
        f'完成 {len(summaries)} 组换位赛、{30*len(summaries):,} 局。每组都是同一批 15 张地图，每张两个座位。',
        '',
        '每次先挑战当时的优胜版本。胜计 1 分，平计 0.5 分，训练组至少得 17/30 才进入复核。'
        '复核组至少得 16/30、两组合计至少得 35/60，且候选两组均无判负，才晋级。'
        '冠军取晋级链的最后一个版本。锁定之后才启用终测地图，并让发布版分别对阵原版和上一任冠军。',
        '',
        '| 晋级版本 | 当时的对手 | 训练胜 / 平 / 负 | 复核胜 / 平 / 负 |',
        '| --- | --- | --- | --- |',
    ]
    def wdl(stats):
        return f"{stats['w']} / {stats['d']} / {stats['l']}"
    for r in promoted:
        rows.append(f"| `{r['name']}` | `{r['opponent']}` | {wdl(r['train'])} | {wdl(r['confirm'])} |")
    coarse = [r for r in history if r['name'].startswith('tune_')]
    if coarse:
        best_coarse = max(coarse, key=lambda r: r['train']['points'])
        rows += ['', f"对冠军做的 {len(coarse)} 组四参数联合粗调都没有达到复核门槛，最好的 `{best_coarse['name']}` 在训练组也只有 "
                 f"{best_coarse['train']['w']} 胜 {best_coarse['train']['d']} 平 {best_coarse['train']['l']} 负，所以发布版沿用冠军自身的参数。"]
    rows += ['', '### 一回合怎样决定出手', '',
             '1. 先计算敌方头部最早能碰到哪些格，以及自己最快多久能回到领地。加速的中间格也会暴露纸带，走两格只消耗一回合。',
             '2. 先检验上回合的路线。在落点、回合号和死亡次数相符时，保留仍然安全的封口候选。若对手留有纸带，另行检查切点与返程。',
             '3. 枚举规则形状的圈。候选必须在 600 回合内封口，且对手最早能碰到任一段纸带的时间要晚于封口。']
    if 'detourTrials' in params:
        rows.append(f"4. 对每回合最多 {params['detourTrials']} 条出门路线，试走零至两段直线，再在实际移动图上广度优先找回程。"
                    '搜索会绕开墙、已有轨迹和刚画的去程，并逐步检查加速格。找到回程后压缩为连续同向的指令段。')
    if 'void searchBeam(' in source:
        width = re.search(r'BEAM_WIDTH = (\d+)',source)[1]
        rows.append(f'   还会逐层扩展合法指令，同时保留至多 {width} 条未封口路线，按沿途价值、扫过面积和回家距离排序；闭合后交给相同的泛洪核算。')
    if 'void directionalThreat(' in source:
        rows.append('   当敌方正在领地外行走时，威胁搜索还会区分朝向与封口状态，并计入其撞墙或切断自身轨迹后从出生点出发的可能。')
    rows += ['', f"最终比较时，用棋盘边缘的四连通泛洪核算整条路线实际能围下的格子。"
             f"自家三分格不会重复计收益，敌方三分格在候选评分里值 3 × {params['enemyWeight']}。"
             f"封口位置奖励受本圈收益限制，收益与奖励之和再除以「指令回合数 + {params['loopOverhead']}」。"
             '机器人输出第一条方向指令，下一回合用新局面重算。', '',
             '### 锁定后的对战成绩', '',
             '终测组另有 15 张未参与选型的地图。连片地形组另有 15 张地图，保留中心对称，使用成片三分地、带缺口的长墙及连续加速格。'
             '下表的地图胜、平、负由同图两局积分相加决定。一胜一负算该图打平。', '',
             '| 地图组 | 对手 | 局胜 / 平 / 负 | 图胜 / 平 / 负 | 己方超时 / 判负 | 己方最长普通回合 |',
             '| --- | --- | --- | --- | --- | --- |']
    for r in release['results']:
        label = '终测' if r['group']=='final' else '连片地形'
        rows.append(f"| {label} | `{r['rival']}` | {wdl(r)} | {r['mw']} / {r['md']} / {r['ml']} | "
                    f"{r['timeouts']} / {r['forfeits']} | {r['max_ms']:.2f} ms |")
    rows += ['', '对局运行的是由决策源码转换并编译的 Windows C# 程序。表中耗时从发送状态后计到收到回应，首回合另计。'
             '本机对 C++ 做语法与编译期行为核验。正式 C++ 二进制的耗时，以及正式平台的地形协议，仍须在对应环境测量。'
             '这些胜率描述本次地图与对手，不能证明全局最优。', '',
             '有两项改动尤其容易误判。放宽 5 回合的封口安全期限，对原版仅 6 胜 24 负，30 局共阵亡 308 次。'
             '把未封口路线的搜索宽度设为 24 时，对绕墙版本在训练组 20 胜 10 负，换到复核组变成 14 胜 16 负。', '',
             '[15 张固定训练图](training/ladder/maps/train.json) · [逐轮晋级记录](training/ladder/decisions.json) · '
             '[交叉对局选型表](training/ladder/selection.json) · [锁定后的逐局记录](training/ladder/rounds)']
    path=ROOT/'圈地策略说明.md'
    doc=path.read_text(encoding='utf8')
    location = doc.index('## 正式规则与训练约定')
    start = doc.find('## 本次选中的比赛版本')
    if start<0: start=location
    doc=doc[:start]+'\n'.join(rows)+'\n\n'+doc[location:]
    begin=doc.index('打开 `code_match.cpp`，搜索')
    end=doc.index('**为什么调低',begin)
    tuning=[
        '打开 `code_match.cpp` 并搜索 **`struct Settings`**。表中数字是本次发布源码的默认值。修改对应字段后重新编译，用同一批地图换位对照。','',
        '| 观察到的问题 | 参数与比赛版默认值 | 怎么改，改后看什么 |','| --- | --- | --- |']
    recommendations={
        'enemyWeight':'对手领地抢得少时可试调高。对照终局分差及自己被反抢的场数。',
        'loopOverhead':'长时间不封口可减小，小圈过多可增大。看封口次数和每次圈得的地分。',
        'positionWeight':'总追着敌人可减小或取 0。观察改动后的头部碰撞和终局胜率。',
        'frontierThreshold':'家里来回换边太多可减小，取 0 关闭主动换边。看领地内停留回合。',
        'cutTargets':'漏掉切点可增至 12，取 0 关闭主动切带搜索。检查击杀数和响应时间。',
        'randomTrials':'可减半或设为 0 评估随机折线的作用。看胜负与最长普通回合耗时。',
        'timeFraction':'超时时可试 0.70，以 50 ms 计算给搜索 35 ms。检查实际裁判的超时记录。',
        'detourTrials':'墙多时可比较当前值和两倍值。设 0 关闭绕墙搜索。对照同图胜率和最长普通回合耗时。'}
    for key in recommendations:
        if key in params:
            desc=recommendations[key]
            left,right=desc.split('。',1)
            tuning.append(f'| {left} | `{key} = {params[key]}` | {right} |')
    doc=doc[:begin]+'\n'.join(tuning)+'\n\n'+doc[end:]
    doc=doc.replace('[本轮训练结果](training/训练报告.md)', '[先前的 12 局地形验证](training/训练报告.md)')
    path.write_text(doc,encoding='utf8')


if __name__=='__main__':
    report()
