// =====================================================================================================
// 圈地比赛机器人（41×41 双人盘，600 回合，普通回合 50 ms，第 0 回合 2000 ms 含进程启动）
// =====================================================================================================
//
// 【怎样读这份文件】
//   建议顺序：main → chooseMove → considerLoop（所有候选最终都在这里评分）→ 其余搜索函数。
//
//   main               通信循环。读 INIT 与出生点，逐回合读 TURN，输出 "t DIR" 并立即 flush。
//   chooseMove         一回合的总决策。按下面的顺序收集候选，最后取评分最高的一条：
//                        0. prepareDistances / prepareRows   算威胁时间、回家距离、行位图
//                        1. 续走上回合的切带返程或圈地路线（续走圈地带 2% 惯性加成）
//                        2. searchCuts       主动切断对方纸带，必须存在已验证的安全返程
//                        3. searchLoops      枚举 L 形 / U 形规则圈
//                        4. frontierMove     本地收益太低时，穿过己方领地去更有价值的边界
//                        5. searchDetours    先走 0~2 段直线，再用 BFS 绕墙找回程
//                        6. searchBeam       逐层扩展全部合法指令，保留 24 条候选，闭合后评分
//                        7. refineLoops      随机扰动最佳路线或随机折线，做最后细化
//                        8. fallback         以上都没有候选时的保命走法：尽快回家
//
// 【注释标记的含义】
//   【可调】       struct Settings 中的日常调参字段。改等号右边的默认值，重新编译即可。
//   【进阶可调】   函数内部写死的权重、阈值和常数。先理解数值含义，一次只改一项，
//                  用同一批地图交换出生位做对照，再决定是否保留。
//   【赛制常量】   由赛规决定，不要修改。
//   【运行时数据】 每回合从裁判输入刷新，搜索过程中只读。
//
// 【坐标、方向、编号】
//   格号 k = y * SIDE + x。x 向右增大，y 向下增大，(0,0) 在左上角，中心是 (20,20)。
//   方向下标：0=U(y-1) 1=D(y+1) 2=L(x-1) 3=R(x+1)。相反方向 = d ^ 1，所以 U/D、L/R 两两配对。
//   玩家 1 的出生点是玩家 0 绕中心旋转 180°。代码从不假设“我是 0 号”，me / opponent 由 INIT 决定。
//
// 【地形与计分（本地训练约定；正式协议以平台为准，详见《圈地策略说明.md》）】
//   '.' 普通格，占后 1 分。          '3' 三分格，占后 3 分。
//   '+' 加速格：进入的当回合沿原方向再多走一格。每回合最多两格，两小步分别结算撞头、切带、封口。
//   '#' 墙：不可占领。撞上立即回出生点、清空自己的纸带、领地保留。墙也阻断四连通泛洪。
//   双方出生点周围 3×3 是保护区，永远不会易主，评分时按 0 分处理。
// =====================================================================================================
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>
using namespace std;

// 【赛制常量】SIDE、TURNS 来自赛规。CELLS 用来分配棋盘空间，UNREACHABLE 标记搜索不可达（远大于 600 回合即可）。
constexpr int SIDE = 41, CELLS = SIDE * SIDE, TURNS = 600, UNREACHABLE = 1000000;
// ACTIVE_DUEL 是“对战打法”总开关，正式比赛恒为 true。
// 训练基线 code_optimized.cpp 通过宏 PAPERBOT_TRAINING_BASELINE 把它关掉：
// 关掉后不再主动切带、不再给封口位置加分、不再主动换边，只剩纯圈地。用来衡量进攻部分的贡献。
#ifdef PAPERBOT_TRAINING_BASELINE
constexpr bool ACTIVE_DUEL = false;
#else
constexpr bool ACTIVE_DUEL = true;
#endif
// 方向向量表。DX / DY / DIRECTIONS 的下标一一对应，搜索里用下标运算代替 if / switch。
constexpr int DX[] = {0, 0, -1, 1}, DY[] = {-1, 1, 0, 0};
constexpr char DIRECTIONS[] = "UDLR";  // 相反方向可通过 direction ^ 1 得到。
using Row = uint64_t;                    // 每行只用最低 41 位。
// 行位图掩码：低 41 位全 1。位运算泛洪时用它裁掉 x >= 41 的位，防止跨行“串位”。
constexpr Row FULL_ROW = (Row(1) << SIDE) - 1;
enum Tile { Plain, Triple, Boost, Wall };
Tile terrain[CELLS];                     // 固定地形，独立于领地与轨迹两层，只在读盘时更新。
// 三个 41×41 的整数层：owner 领地归属，trail 轨迹归属，protectedBy 保护区归属。-1 表示无。
int owner[CELLS], trail[CELLS], protectedBy[CELLS];
// 【运行时数据】下面的编号、时限、分数和位置由裁判输入，搜索时会随局面更新。
int me, opponent;                        // 己方和对方的编号，取 0 或 1。
int turnNumber, moveLimit, initLimit;     // TURN 编号从 0 起，后两个时限的单位为毫秒。
int spawn[2];                            // 出生点格号，也用于推算对手复活后的威胁。
// score 是 P 行提供的当前领地分数，deaths 用于识别刚复活后的旧计划。
struct Player { int cell, direction, trailLength, score, deaths; };
Player player[2];

// 【调参入口】修改下面的默认值后重新编译。一次改一项，用相同的地图交换出生位对照。
// 快速索引：
//   想更激进抢敌地     → enemyWeight         想更早收线或更偏大圈 → loopOverhead
//   想更贴近对手封口   → positionWeight      想少在家里来回换边   → frontierThreshold
//   想多看几个切点     → cutTargets          想测随机细化的贡献   → randomTrials
//   想测绕墙搜索的贡献 → detourTrials       出现超时想留余量     → timeFraction
struct Settings {
    // 【可调】搜索使用裁判单步时限的比例，取 0 到 1 之间。50 ms 时限乘该值就是搜索预算。调低会给读盘、输出与系统调度留出更多时间。
    double timeFraction = 0.78;

    // 【可调】同等地形下，敌方地相对中立地的估值倍数。敌方三分格的候选收益为 3 乘此数。调高更重视抢地，取 2 对应一次易手造成的实际分差变化。
    double enemyWeight = 2.5;

    // 【可调】比较路线时给耗时额外加上的回合数，建议非负。调高更鼓励大圈，调低更偏向短圈。它也会改变圈地和切带的相对吸引力。
    double loopOverhead = 20.0;

    // 【可调】封口点每靠近对手一回合的估值奖励。取 0 只按圈地收益计这一项。调高会鼓励往对手方向收线，最终奖励受预计圈地收益封顶。
    double positionWeight = 4.0;

    // 【可调】本地圈地评分低于这个门槛时，才考虑从己方领地内部走向另一处边界。调高更容易换边，取 0 关闭主动换边。
    double frontierThreshold = 1.25;

    // 【可调】每个起手方向最多检查的敌带候选数。取 0 关闭主动切带搜索；从 8 增至 12 可多看切点，受本阶段时间预算限制。
    int cutTargets = 8;

    // 【可调】每回合随机微调折线路线的尝试上限。取 0 关闭最后的随机细化，规则形状枚举仍会运行。可减半比较有效收益及耗时。
    int randomTrials = 4000;

    // 【可调】每回合尝试多少种出门路线，再按实际地形寻找最短的绕墙回程。取 0 关闭绕墙搜索。可从默认值减半做换位对照，增加次数也受时间预算限制。
    int detourTrials = 256;
} settings;

// ---- 计时 ------------------------------------------------------------------------------------------
// turnStart 在 readTurn 读完 TURN 编号时置位，所以 budgetMs 从“收到回合号”开始算，
// 不包含上一回合的输出时间。elapsedMs 在所有搜索循环里被周期性检查，一旦超预算立即返回当前最佳。
chrono::steady_clock::time_point turnStart;
double budgetMs;
double elapsedMs() {
    return chrono::duration<double, milli>(chrono::steady_clock::now() - turnStart).count();
}

// ---- 移动图 ----------------------------------------------------------------------------------------
// 一条指令是一回合。first 是第一个经过的格，last 是回合终点。
// 普通格 first == last。训练地形约定：进入加速格立即再走一格，每回合最多两格。
// last == -1 表示会撞墙或越界。first 仍可能有效，因为撞墙前已经经过它。
struct Move { int first, last; };
Move moves[CELLS][4];                    // moves[格][方向] 由 buildMovement 预计算，整局不变。
struct Incoming { int from, direction; };
vector<Incoming> predecessors[CELLS];   // 加速边常为单向，回家搜索需要真实的反向边。
int neighbor(int cell, int direction) {
    int x = cell % SIDE + DX[direction], y = cell / SIDE + DY[direction];
    return x >= 0 && x < SIDE && y >= 0 && y < SIDE ? y * SIDE + x : -1;
}
// 把地形编译成移动表：撞墙 / 越界 → first = -1；加速格 → last = 再走一格；第二格撞墙 → last = -1。
// 同时建立反向边表 predecessors，供 homeTurns 从“领地”反向 BFS 到每个格子。
void buildMovement() {
    for (auto& list : predecessors) list.clear();
    for (int cell = 0; cell < CELLS; ++cell) {
        for (int d = 0; d < 4; ++d) {
            int first = neighbor(cell, d);
            if (terrain[cell] == Wall || first < 0 || terrain[first] == Wall) first = -1;
            int last = first;
            if (first >= 0 && terrain[first] == Boost) last = neighbor(first, d);
            if (last >= 0 && terrain[last] == Wall) last = -1;
            moves[cell][d] = {first, last};
            if (last >= 0) predecessors[last].push_back({cell, d});
        }
    }
}

// ---- 通信协议 --------------------------------------------------------------------------------------
// 训练协议：INIT → 两行 SPAWN →（可选）TERRAIN + 41 行 → 之后每回合 TURN … END。
// 普通盘省略 TERRAIN，buildMovement 以全普通格初始化；读到 TERRAIN 时再重建移动表。
bool readTerrain() {
    for (int y = 0; y < SIDE; ++y) {
        string row;
        if (!(cin >> row) || row.size() != SIDE) return false;
        for (int x = 0; x < SIDE; ++x) {
            Tile tile;
            switch (row[x]) {
                case '.': tile = Plain; break;
                case '3': tile = Triple; break;
                case '+': tile = Boost; break;
                case '#': tile = Wall; break;
                default: return false;
            }
            terrain[y * SIDE + x] = tile;
        }
    }
    buildMovement();
    return true;
}
// 读一个 41 行的归属层。'.' → -1，'0' / '1' → 玩家编号。任何其他字符都视为协议错误。
bool readLayer(const string& expected, int* layer) {
    string label, row;
    if (!(cin >> label) || label != expected) return false;
    for (int y = 0; y < SIDE; ++y) {
        if (!(cin >> row) || row.size() != SIDE) return false;
        for (int x = 0; x < SIDE; ++x) {
            char c = row[x];
            if (c != '.' && c != '0' && c != '1') return false;
            layer[y * SIDE + x] = c == '.' ? -1 : c - '0';
        }
    }
    return true;
}
// 读一回合。返回 false 表示输入结束或格式错误，main 随即退出（裁判只会收到已输出的回合回应）。
bool readTurn() {
    string label;
    if (!(cin >> label)) return false;
    if (label == "TERRAIN") {
        if (!readTerrain() || !(cin >> label)) return false;
    }
    if (label != "TURN" || !(cin >> turnNumber)) return false;
    turnStart = chrono::steady_clock::now();   // 从这一刻开始计本回合预算
    for (int i = 0; i < 2; ++i) {
        int id, x, y;
        char facing;
        Player p{};
        if (!(cin >> label >> id >> x >> y >> facing >> p.trailLength >> p.score >> p.deaths)) return false;
        if (label != "P" || id < 0 || id >= 2 || x < 0 || x >= SIDE || y < 0 || y >= SIDE) return false;
        auto index = string(DIRECTIONS).find(facing);
        if (index == string::npos) return false;
        p.cell = y * SIDE + x;
        p.direction = static_cast<int>(index);
        player[id] = p;
    }
    return readLayer("OWNER", owner) && readLayer("TRAIL", trail) && cin >> label && label == "END";
}

// =====================================================================================================
// 二、距离与威胁
// =====================================================================================================
// 这两种距离都以“指令回合”为单位。对手可以在加速途中切带，不必停在目标格。
int enemyTouch[CELLS];   // 从对手当前头部出发，最早几回合可以碰到每个格子。
int homeTurns[CELLS];    // 从各格到任一己方领地的最短回合数，绕开已有纸带。
int enemyHomeTurn;       // 对手最早能封口的回合数，主动切带通常要在此之前完成。
int oldTrailDeadline;    // 对手最快能切到己方任意一格现有纸带的时间。
vector<int> existingTrail;   // 本回合开始时己方已经画在外面的全部纸带格。
// computeThreat：以 start 为源点做 BFS，边是 moves[][]（含加速），得到“第 t 回合能碰到哪些格”。
// touch 同时记录加速的中间格，所以对手即使只是路过也能切到。initialDirection >= 0 时，
// 第一步不能掉头（掉头会被裁判视为无效并沿用原方向）。这是对手“最早可能到达”的下界估计，
// 不考虑对手会不会真的这么走，因此是保守的。
void computeThreat(int start, int initialDirection, int* touch) {
    int arrival[CELLS], queue[CELLS], begin = 0, end = 0;
    fill(arrival, arrival + CELLS, UNREACHABLE);
    fill(touch, touch + CELLS, UNREACHABLE);
    arrival[start] = touch[start] = 0;
    queue[end++] = start;
    while (begin < end) {
        int cell = queue[begin++], t = arrival[cell] + 1;
        for (int d = 0; d < 4; ++d) {
            if (cell == start && initialDirection >= 0 && d == (initialDirection ^ 1)) continue;
            Move step = moves[cell][d];
            if (step.first < 0) continue;
            touch[step.first] = min(touch[step.first], t);
            if (step.last < 0) continue;
            touch[step.last] = min(touch[step.last], t);
            if (arrival[step.last] == UNREACHABLE) {
                arrival[step.last] = t;
                queue[end++] = step.last;
            }
        }
    }
    // 对手在领地里可以绕回起点后从背后离开。补上这条保守下界，避免高估安全时间。
    if (initialDirection >= 0) {
        static int unrestricted[CELLS];
        computeThreat(start, -1, unrestricted);
        for (int k = 0; k < CELLS; ++k) touch[k] = min(touch[k], 2 + unrestricted[k]);
    }
}
int respawnTouch[CELLS];                // 从对手出生点到各格的最短触及时间，只需算一次地图。
// 每回合刷新四张表：enemyTouch、existingTrail、oldTrailDeadline、enemyHomeTurn、homeTurns。
//  - oldTrailDeadline：己方现有纸带中最早被对手碰到的时间。新圈的 deadline 从它起算，续走时不会忘掉旧带。
//  - enemyHomeTurn  ：对手领地中最早被对手自己碰到的回合 = 它最快能封口的回合。切带必须赶在这之前。
//  - homeTurns      ：从己方领地反向 BFS，穿过任何己方纸带的边都跳过，所以它表示“绕开自己纸带回家”的距离。
void prepareDistances() {
    computeThreat(player[opponent].cell, player[opponent].direction, enemyTouch);
    existingTrail.clear();
    oldTrailDeadline = enemyHomeTurn = UNREACHABLE;
    int queue[CELLS], begin = 0, end = 0;
    fill(homeTurns, homeTurns + CELLS, UNREACHABLE);
    for (int cell = 0; cell < CELLS; ++cell) {
        if (trail[cell] == me) {
            existingTrail.push_back(cell);
            oldTrailDeadline = min(oldTrailDeadline, enemyTouch[cell]);
        }
        if (owner[cell] == opponent) enemyHomeTurn = min(enemyHomeTurn, enemyTouch[cell]);
        if (owner[cell] == me && terrain[cell] != Wall && trail[cell] != me) {
            homeTurns[cell] = 0;
            queue[end++] = cell;
        }
    }
    while (begin < end) {
        int cell = queue[begin++];
        for (Incoming edge : predecessors[cell]) {
            Move step = moves[edge.from][edge.direction];
            if (homeTurns[edge.from] != UNREACHABLE || trail[step.first] == me || trail[edge.from] == me) continue;
            homeTurns[edge.from] = homeTurns[cell] + 1;
            queue[end++] = edge.from;
        }
    }
}

// =====================================================================================================
// 三、行位图与真实圈地收益
// =====================================================================================================
// 每行的 41 个格压进一个 64 位整数，泛洪时整行并行运算，比逐格 BFS 快一个量级。
//   fixedWall   ：泛洪时视为墙的格（墙 + 己方领地 + 己方现有纸带），候选路线的新纸带会临时加进去。
//   tripleMask  ：三分格位置（排除墙与敌方保护区）。
//   neutralMask ：中立格位置。      rivalMask：敌方领地位置（排除敌方保护区）。
Row fixedWall[SIDE], tripleMask[SIDE], neutralMask[SIDE], rivalMask[SIDE];
// 单格在“候选评分”里的价值：己方地、墙、敌方保护区都是 0；中立地按地形 1 或 3 分；
// 敌方地再乘 enemyWeight（取 2 时正好等于一次易手造成的实际分差：对方 -x，我方 +x）。
double scoreOfCell(int cell) {
    if (terrain[cell] == Wall || owner[cell] == me || protectedBy[cell] == opponent) return 0;
    double points = terrain[cell] == Triple ? 3.0 : 1.0;
    return owner[cell] == opponent ? points * settings.enemyWeight : points;
}
// 把三个整数层压成行位图。每回合进入 chooseMove 时调用一次。
void prepareRows() {
    for (int y = 0; y < SIDE; ++y) {
        Row barrier = 0, triple = 0, neutral = 0, rival = 0;
        for (int x = 0; x < SIDE; ++x) {
            int k = y * SIDE + x;
            Row bit = Row(1) << x;
            if (terrain[k] == Wall || owner[k] == me || trail[k] == me) barrier |= bit;
            if (terrain[k] == Wall || protectedBy[k] == opponent) continue;
            if (terrain[k] == Triple) triple |= bit;
            if (owner[k] < 0) neutral |= bit;
            if (owner[k] == opponent) rival |= bit;
        }
        fixedWall[y] = barrier;
        tripleMask[y] = triple;
        neutralMask[y] = neutral;
        rivalMask[y] = rival;
    }
}
// 行位图的泛洪：seeds 是本行已可达的格，open 是本行可通行的格，返回本行沿水平方向能扩展到的全部格。
// 用倍增 shift 把连续 open 段一次性填满，左右各做一遍。加速只影响移动，封闭区域仍按上下左右四连通计算。
Row spread(Row seeds, Row open) {
    Row left = seeds, right = seeds, leftOpen = open, rightOpen = open;
    for (int shift = 1; shift < SIDE; shift *= 2) {
        left |= leftOpen & (left << shift);
        right |= rightOpen & (right >> shift);
        leftOpen &= leftOpen << shift;
        rightOpen &= rightOpen >> shift;
    }
    return left | right;
}
// 一条被模拟过的路线。turns 计方向指令数，landing 是封口回合的最终落点。
// deadline 取沿途所有暴露格中最早的敌方到达时间，必须严格晚于封口。
// newTrail 是模拟出门后实际经过的每一格，包括加速的中间格，供 enclosedGain 当墙用。
struct Loop {
    int turns = 0, landing = -1, deadline = UNREACHABLE;
    vector<int> newTrail;
};
// 真实收益：把“己方领地 + 己方现有纸带 + 本路线新纸带 + 墙”当作墙，从棋盘四边向内泛洪，
// 到达不了的非墙格全部算被围住。轨迹格本身按 scoreOfCell 计，被围的中立 / 敌方格按地形分计。
// 这是和裁判 _enclosed 完全一致的四连通定义，所以评分不会和实际结算产生偏差。
double enclosedGain(const Loop& loop) {
    Row wall[SIDE], reachable[SIDE];
    copy(fixedWall, fixedWall + SIDE, wall);
    double gain = 0;
    for (int k : existingTrail) gain += scoreOfCell(k);
    for (int k : loop.newTrail) {
        wall[k / SIDE] |= Row(1) << (k % SIDE);
        gain += scoreOfCell(k);
    }
    Row edges = Row(1) | (Row(1) << (SIDE - 1));
    for (int y = 0; y < SIDE; ++y)
        reachable[y] = (FULL_ROW & ~wall[y]) & (y == 0 || y == SIDE - 1 ? FULL_ROW : edges);
    bool changed = true;
    while (changed) {
        if (elapsedMs() >= budgetMs) return -1;   // 超预算返回 -1，调用方会把该路线当作无收益
        changed = false;
        for (int pass = 0; pass < 2; ++pass) {       // 正反两个扫描方向各做一遍，加速收敛
            for (int i = 0; i < SIDE; ++i) {
                int y = pass == 0 ? i : SIDE - 1 - i;
                Row open = FULL_ROW & ~wall[y];
                Row vertical = (y ? reachable[y - 1] : 0) | (y + 1 < SIDE ? reachable[y + 1] : 0);
                Row next = spread(reachable[y] | (open & vertical), open);
                changed |= next != reachable[y];
                reachable[y] = next;
            }
        }
    }
    for (int y = 0; y < SIDE; ++y) {
        Row inside = FULL_ROW & ~wall[y] & ~reachable[y];
        Row neutral = inside & neutralMask[y], rival = inside & rivalMask[y];
        // 三分格在基础分中已占 1 分，只补 2 分。敌方三分格同样乘抢地权重。
        gain += __builtin_popcountll(neutral) + 2 * __builtin_popcountll(neutral & tripleMask[y]);
        gain += settings.enemyWeight * (__builtin_popcountll(rival) + 2 * __builtin_popcountll(rival & tripleMask[y]));
    }
    return gain;
}


// =====================================================================================================
// 四、路线表示、模拟与评分
// =====================================================================================================
// 一段沿同一方向走若干回合。turns == -1 表示直走到封口或遇到障碍。
struct Leg { int direction, turns; };
// 一条候选路线 = 若干段首尾相接的 Leg。16 段足够表示 BFS 回程压缩后的任何路线。
struct Plan {
    Leg legs[16]{};
    int count = 0;
};
// 当前最佳候选。rate 是评分（每回合的估计收益），direction 是本回合要输出的方向，
// loop 保存整条路线供下一回合续走，escape 只在“本步就切带”时保存已验证的返程指令。
struct Choice {
    double rate = 0;                    // 用每回合的估算得分比较不同圈地/截击方案。
    int direction = -1;
    Plan loop;
    vector<int> escape;                 // 本步切带后，已经验证的逐回合返程方向。
};
// 搜索数千条候选时，用模拟编号标记新纸带，省去为每条路线清空整张访问表的开销。
unsigned visitedStamp[CELLS], simulationId;
// 按裁判的移动规则逐回合模拟一条 Plan，直到它封口（回到己方领地）或失败。
// 失败包括：掉头、撞墙、踩到任何轨迹（含自己的）、自交、封口当回合又出门。
// 成功时填充 loop.turns / landing / deadline / newTrail。所有搜索函数最后都调用它，保证规则一致。
bool simulateLoop(const Plan& plan, Loop& loop) {
    if (++simulationId == 0) { fill(visitedStamp, visitedStamp + CELLS, 0u); ++simulationId; }
    int cell = player[me].cell, heading = player[me].direction;
    bool outside = !existingTrail.empty();
    loop.turns = 0;
    loop.deadline = oldTrailDeadline;
    loop.newTrail.clear();
    for (int j = 0; j < plan.count; ++j) {
        Leg leg = plan.legs[j];
        if (leg.direction == (heading ^ 1)) return false;
        int limit = leg.turns < 0 ? SIDE : leg.turns;
        for (int i = 0; i < limit; ++i) {
            Move move = moves[cell][leg.direction];
            if (move.last < 0) return false;
            ++loop.turns;
            int path[] = {move.first, move.last};
            int length = move.first == move.last ? 1 : 2;
            for (int part = 0; part < length; ++part) {
                int k = path[part];
                // 踩敌带会引起复活，交由进攻搜索处理；这里单独评价纯圈地。
                if (trail[k] >= 0 || visitedStamp[k] == simulationId) return false;
                if (owner[k] == me) {
                    if (outside) {
                        // 第一小步已封口、第二步又出门，会形成新轨迹，单圈模型跳过。
                        if (owner[move.last] != me || trail[move.last] >= 0) return false;
                        loop.landing = move.last;
                        return true;
                    }
                } else {
                    outside = true;
                    visitedStamp[k] = simulationId;
                    loop.newTrail.push_back(k);
                    loop.deadline = min(loop.deadline, enemyTouch[k]);
                }
            }
            cell = move.last;
        }
        heading = leg.direction;
    }
    return false;
}

// considerLoop —— 所有候选路线的统一评分入口。
// 返回值：路线能在几回合后封口（失败时返回 UNREACHABLE），searchLoops 用它来给 U 形剪枝。
// 评分公式：
//     advance = enemyTouch[我的当前格] - enemyTouch[封口落点]    （> 0 表示封口点比现在更靠近对手）
//     bonus   = clamp(positionWeight * advance, -30% * gain, +60% * gain)   （ACTIVE_DUEL 关闭时恒为 0）
//     rate    = bias * (gain + bonus) / (loop.turns + loopOverhead)
// 直觉：rate 是“每回合能兑现多少估计分”。loopOverhead 越大，长圈的边际成本越低，就越偏向大圈。
// 例：短圈 4 回合拿 8 分、长圈 14 回合拿 12 分。参数取 20 时 8/24=0.33 < 12/34=0.35，选长圈；
//     参数取 10 时 8/14=0.57 > 12/24=0.50，选短圈。
// 硬性安全条件：对手能碰到任何一段暴露纸带的回合必须晚于封口回合（deadline > turns），且封口必须在终局前完成。
// 这条线是故意保守的：实验里允许“多暴露 5 回合”的版本 30 局阵亡 308 次，只赢 6 局。
int considerLoop(const Plan& plan, Choice& best, double bias = 1.0) {
    static Loop loop;
    if (!simulateLoop(plan, loop)) return UNREACHABLE;
    if (loop.turns > TURNS - turnNumber || loop.deadline <= loop.turns) return loop.turns;
    double gain = enclosedGain(loop);
    if (gain <= 0) return loop.turns;
    int advance = enemyTouch[player[me].cell] - enemyTouch[loop.landing];
    // 【进阶可调】位置奖励的上下限 -0.30 / +0.60：避免一个离敌人很近的落点让一条几乎没收益的路线胜出。
    double bonus = ACTIVE_DUEL ? max(-0.30 * gain, min(0.60 * gain, settings.positionWeight * advance)) : 0.0;
    double rate = bias * (gain + bonus) / (loop.turns + settings.loopOverhead);
    if (rate > best.rate) {
        best.rate = rate;
        best.direction = plan.legs[0].direction;
        best.loop = plan;
        best.escape.clear();
    }
    return loop.turns;
}

// 这一步是否会撞墙或踩到自己的纸带（都是必死）。
bool hitsOwnTrail(Move move) {
    return move.last < 0 || trail[move.first] == me || trail[move.last] == me;
}
// 保命走法。在不出界、不踩自己纸带、不掉头的方向里，选回家距离最短的一步；
// 距离相同时选对手最早触及时间更晚的一步（离敌人更远）。全部不可行时沿用当前方向。
int fallback() {
    int bestDirection = player[me].direction, shortest = UNREACHABLE + 1, bestSlack = -1;
    for (int d = 0; d < 4; ++d) {
        Move step = moves[player[me].cell][d];
        if (d == (player[me].direction ^ 1) || hitsOwnTrail(step)) continue;
        int distance = homeTurns[step.last];
        int slack = min(enemyTouch[step.first], enemyTouch[step.last]);
        if (distance < shortest || (distance == shortest && slack > bestSlack)) {
            bestDirection = d; shortest = distance; bestSlack = slack;
        }
    }
    return bestDirection;
}

// 从切点落脚处找退路。blocked 包含去程已经画出的纸带；禁止倒车，也不能从加速中途拐弯。
// 搜索出的最短路不会重复落脚，但加速可能交叉某条中间格，因此还要逐格复查。
// 两道检查：
//   1. BFS 最短路：从 start 出发，不踩 blocked、任何轨迹，也不能“第一小步在己方地、第二小步却出了门”。
//   2. 逐格复走：返程新画的每一格，对手从出生点赶来所需时间 cutTurn + respawnTouch[k] 必须晚于到家回合 finish，
//      并且路线不能自交（加速的中间格可能与后续落脚点重合）。
bool findEscape(int start, int heading, const bool* blocked, int cutTurn, int exposedUntil,
                vector<int>& route, double stopMs) {
    route.clear();
    if (owner[start] == me) return true;
    int parent[CELLS], parentDirection[CELLS], queue[CELLS];
    fill(parent, parent + CELLS, -1);
    int begin = 0, end = 0, goal = -1;
    parent[start] = start;
    queue[end++] = start;
    while (begin < end && goal < 0) {
        if ((begin & 127) == 0 && elapsedMs() >= stopMs) return false;
        int cell = queue[begin++];
        for (int d = 0; d < 4; ++d) {
            Move step = moves[cell][d];
            if ((cell == start && d == (heading ^ 1)) || step.last < 0) continue;
            if (parent[step.last] >= 0 || blocked[step.first] || blocked[step.last]) continue;
            if (owner[step.first] == me && owner[step.last] != me) continue;
            parent[step.last] = cell;
            parentDirection[step.last] = d;
            if (owner[step.last] == me) { goal = step.last; break; }
            queue[end++] = step.last;
        }
    }
    if (goal < 0) return false;
    for (int k = goal; k != start; k = parent[k]) route.push_back(parentDirection[k]);
    reverse(route.begin(), route.end());
    int finish = cutTurn + static_cast<int>(route.size());
    if (finish > TURNS - turnNumber || exposedUntil <= finish) return false;
    bool drawn[CELLS]{};
    int cell = start;
    for (int d : route) {
        Move step = moves[cell][d];
        int path[] = {step.first, step.last};
        for (int j = 0; j < (step.first == step.last ? 1 : 2); ++j) {
            int k = path[j];
            if (drawn[k]) return false;
            if (owner[k] != me) {
                if (cutTurn + respawnTouch[k] <= finish) return false;
                drawn[k] = true;
            }
        }
        cell = step.last;
    }
    return true;
}

// =====================================================================================================
// 五、主动切带
// =====================================================================================================
// 来路指令也要记录：加速使上一个落点可能相距两格，无法简单反推。
struct SearchNode { int parent, direction, turns; bool outside; };
// 评估一个候选切点。tree 是按起手方向建立的 BFS 树，from 是切点前一格，direction 是切入方向。
// cutTurn = 走到切点需要的回合数（含本回合）。流程：
//   1. 可行性：必须赶在对手封口前（cutTurn <= enemyHomeTurn），且不能让对手先切到己方旧带。
//      若恰好同回合，只有第一小步就踩到敌带才算成功（对手可能已在第一小步封口）。
//   2. 估值：【进阶可调】6.0 + 1.5 × 对手纸带长度。与当前最佳 rate 比较，不够好就直接放弃，省下返程 BFS。
//   3. 重放去程：把路径每一格画成 blocked；任何暴露格被对手在 cutTurn 之前碰到则放弃。
//   4. findEscape 找返程，失败则放弃。
//   5. 评分：【进阶可调】value / (cutTurn + 2.0 + 0.35 × 返程长度)。只有 cutTurn == 1（本回合就切）时保存返程指令。
void considerCut(const SearchNode* tree, int from, int direction, int firstDirection,
                 Choice& best, double stopMs) {
    int cutTurn = tree[from].turns + 1;
    if (cutTurn > enemyHomeTurn || cutTurn > TURNS - turnNumber || oldTrailDeadline <= cutTurn) return;
    // 同回合的第二小步才切到时，对方可能已在第一小步封口。
    if (cutTurn == enemyHomeTurn && trail[moves[from][direction].first] != opponent) return;
    // 【进阶可调】切带基础估值是 6.0，对手每多一格纸带再加 1.5。
    // 已找到安全切点却总是选择圈地时，可单独上调基础值。只想多追长纸带时，上调每格加值。
    double value = 6.0 + 1.5 * player[opponent].trailLength;
    if (value / (cutTurn + 2.0) <= best.rate) return;
    vector<int> path{direction};
    for (int k = from; k != player[me].cell; k = tree[k].parent) path.push_back(tree[k].direction);
    reverse(path.begin(), path.end());
    bool blocked[CELLS]{};
    int exposedUntil = UNREACHABLE;
    for (int k : existingTrail) {
        blocked[k] = true;
        exposedUntil = min(exposedUntil, cutTurn + respawnTouch[k]);
    }
    int cell = player[me].cell;
    bool outside = !existingTrail.empty();
    for (size_t action = 0; action < path.size(); ++action) {
        int d = path[action];
        Move step = moves[cell][d];
        int parts[] = {step.first, step.last};
        for (int i = 0; i < (step.first == step.last ? 1 : 2); ++i) {
            int k = parts[i];
            if (blocked[k]) return;
            if (owner[k] == me) {
                // 保守地只考虑一次出击。回家封口后再次出门的路径留给下一回合再规划。
                if (outside && (action + 1 != path.size() || owner[step.last] != me)) return;
            } else {
                if (enemyTouch[k] <= cutTurn) return;
                outside = blocked[k] = true;
                exposedUntil = min(exposedUntil, cutTurn + respawnTouch[k]);
            }
        }
        cell = step.last;
    }
    vector<int> escape;
    if (!findEscape(cell, direction, blocked, cutTurn, exposedUntil, escape, stopMs)) return;
    // 【进阶可调】返程每多一回合，分母增加 0.35。上调会更偏爱切完能很快回家的路线。
    double rate = value / (cutTurn + 2.0 + 0.35 * escape.size());
    if (rate > best.rate) {
        best.rate = rate;
        best.direction = firstDirection;
        best.loop.count = 0;
        best.escape.clear();
        if (cutTurn == 1) best.escape = escape;
    }
}

// 主动切带搜索。对手没有纸带时直接返回。
// 对每个合法起手方向做一次 BFS（每个起手最多评估 cutTargets 个切点）。树上不允许掉头、不允许踩自己纸带、
// 不允许回家封口后再次出门。碰到敌带格的边交给 considerCut 评估。stopMs 限制总耗时（chooseMove 给 25% 预算）。
void searchCuts(Choice& best, double stopMs) {
    if (player[opponent].trailLength == 0) return;
    int start = player[me].cell;
    // 分起手建立搜索树，同一敌带可从不同方向切入。碰到的第一个敌带格就会触发切带。
    for (int first = 0; first < 4 && elapsedMs() < stopMs; ++first) {
        if (first == (player[me].direction ^ 1)) continue;
        SearchNode tree[CELLS];
        bool seen[CELLS]{};
        int queue[CELLS], begin = 0, end = 0, checked = 0;
        tree[start] = {start, player[me].direction, 0, !existingTrail.empty()};
        seen[start] = true;
        queue[end++] = start;
        while (begin < end && checked < settings.cutTargets) {
            if ((begin & 31) == 0 && elapsedMs() >= stopMs) return;
            int cell = queue[begin++];
            for (int d = 0; d < 4; ++d) {
                if ((cell == start && d != first) || d == (tree[cell].direction ^ 1)) continue;
                Move step = moves[cell][d];
                if (hitsOwnTrail(step)) continue;
                int turns = tree[cell].turns + 1;
                if (turns > enemyHomeTurn || turns > TURNS - turnNumber) continue;
                if (trail[step.first] == opponent || trail[step.last] == opponent) {
                    considerCut(tree, cell, d, first, best, stopMs);
                    ++checked;
                    continue;
                }
                if (seen[step.last]) continue;
                bool left = tree[cell].outside || owner[step.first] != me;
                if ((tree[cell].outside && owner[step.first] == me) || (left && owner[step.last] == me)) continue;
                seen[step.last] = true;
                tree[step.last] = {cell, d, turns, left || owner[step.last] != me};
                queue[end++] = step.last;
            }
        }
    }
}

// =====================================================================================================
// 六、规则形状圈：L 形与 U 形
// =====================================================================================================
// 先走 a 回合，再拐弯直走到封口（L 形）；或再拐回来（U 形，第三条边与第一条边反向）。
// a 从 1 到 40 递增，先短后长。closedStraight[first] 记录“这个起手方向直走就能封口”，避免重复评估。
// considerLoop 返回封口回合，用来限制 U 形侧边长度：既不能超过终局，也不能撞上已经知道的更短封口。
void searchLoops(Choice& best, double stopMs) {
    int remaining = TURNS - turnNumber;
    bool closedStraight[4]{};
    // 交错检查各个起手，先短后长。优先枚举 L 形与 U 形路线，边长单位仍是回合。
    for (int a = 1; a < SIDE && a <= remaining; ++a) {
        for (int first = 0; first < 4; ++first) {
            if (elapsedMs() >= stopMs) return;
            if (closedStraight[first] || first == (player[me].direction ^ 1)) continue;
            for (int side = first < 2 ? 2 : 0, end = side + 2; side < end; ++side) {
                Plan plan;
                plan.legs[0] = {first, a}; plan.legs[1] = {side, -1}; plan.count = 2;
                int closedAt = considerLoop(plan, best);
                if (closedAt <= a) { closedStraight[first] = true; break; }
                plan.count = 3;
                plan.legs[2] = {first ^ 1, -1};
                int maxSide = min(SIDE - 1, min(remaining - a - 1, closedAt - a - 1));
                for (int b = 1; b <= maxSide; ++b) {
                    if ((b & 7) == 0 && elapsedMs() >= stopMs) return;
                    plan.legs[1].turns = b;
                    considerLoop(plan, best);
                }
            }
        }
    }
}
// xorshift32 伪随机数。固定种子，所以同一局面、同一搜索顺序下结果可复现，便于复盘。
int randomBelow(int limit) {
    static uint32_t state = 2463534242u;
    state ^= state << 13; state ^= state >> 17; state ^= state << 5;
    return static_cast<int>(state % limit);
}

// =====================================================================================================
// 七、绕墙回程（searchDetours）
// =====================================================================================================
// 动机：规则形状只会走直线，一堵墙就能让整条路线作废。这里先试探 0~2 段直线出门，
// 再从落点用 BFS 在真实移动图上找最短回家路，自然就会绕过墙和已有纸带。
// 全局数组用 detourId 做“代次戳”，每次 tryDetour 自增一次，省去清空整张表。
int detourId, detourBlocked[CELLS], detourSeen[CELLS], detourParent[CELLS], detourDirection[CELLS];
int detourLength[CELLS], detourQueue[CELLS], detourBack[CELLS];
// 第一步：重放 plan 的前缀，把经过的外部格标成 detourBlocked，同时收紧 deadline。
// 第二步：BFS。扩展条件：不掉头、不踩墙 / 任何轨迹 / 前缀纸带、到达后仍来得及回家（arrival + homeTurns < deadline）。
//          rotation 是四个方向的起始偏移，让不同尝试以不同顺序探索邻格，增加候选多样性。
// 第三步：从找到的第一个己方领地格沿 parent 回溯，倒序得到回程方向，再把连续同向的指令压成一段 Leg，
//          追加到 plan 后交给 considerLoop 做完整模拟与评分。所以绕墙路线的安全性与收益标准和规则圈完全一致。
void tryDetour(Plan& plan, Choice& best, int rotation) {
    ++detourId;
    int cell = player[me].cell, heading = player[me].direction;
    int spent = 0, deadline = min(TURNS - turnNumber + 1, oldTrailDeadline);
    bool outside = !existingTrail.empty();
    for (int j = 0; j < plan.count; ++j) {
        Leg leg = plan.legs[j];
        if (leg.direction == (heading ^ 1)) return;
        for (int i = 0; i < leg.turns; ++i) {
            Move step = moves[cell][leg.direction];
            if (step.last < 0) return;
            ++spent;
            for (int part = 0; part < (step.first == step.last ? 1 : 2); ++part) {
                int k = part == 0 ? step.first : step.last;
                if (trail[k] >= 0 || detourBlocked[k] == detourId) return;
                if (owner[k] == me) {
                    if (outside) return;
                } else {
                    outside = true;
                    detourBlocked[k] = detourId;
                    deadline = min(deadline, enemyTouch[k]);
                }
            }
            cell = step.last;
        }
        heading = leg.direction;
    }
    if (!outside || spent + homeTurns[cell] >= deadline) return;
    int begin = 0, end = 0, goal = -1;
    detourSeen[cell] = detourId;
    detourLength[cell] = spent;
    detourDirection[cell] = heading;
    detourQueue[end++] = cell;
    while (begin < end && goal < 0) {
        int current = detourQueue[begin++];
        int arrival = detourLength[current] + 1;
        for (int j = 0; j < 4; ++j) {
            int d = (j + rotation) & 3;
            Move step = moves[current][d];
            if (d == (detourDirection[current] ^ 1) || step.last < 0) continue;
            if (detourSeen[step.last] == detourId || detourBlocked[step.first] == detourId ||
                detourBlocked[step.last] == detourId || trail[step.first] >= 0 || trail[step.last] >= 0) continue;
            if (arrival + homeTurns[step.last] >= deadline ||
                (owner[step.first] == me && owner[step.last] != me)) continue;
            detourSeen[step.last] = detourId;
            detourParent[step.last] = current;
            detourDirection[step.last] = d;
            detourLength[step.last] = arrival;
            if (owner[step.last] == me) { goal = step.last; break; }
            detourQueue[end++] = step.last;
        }
    }
    if (goal < 0) return;
    int length = 0;
    for (int k = goal; k != cell; k = detourParent[k]) detourBack[length++] = detourDirection[k];
    while (length > 0) {
        int d = detourBack[--length];
        if (plan.count > 0 && plan.legs[plan.count - 1].direction == d) {
            ++plan.legs[plan.count - 1].turns;
        } else {
            if (plan.count == 16) return;
            plan.legs[plan.count] = {d, 1};
            ++plan.count;
        }
    }
    if (plan.count > 0) considerLoop(plan, best);
}
// 随机生成前缀并调用 tryDetour。i == 0 时不走前缀，直接从当前位置 BFS 回家（纯“绕路收线”）。
// 【进阶可调】前缀长度：第一条边 1~10 回合，第二条边 1~12 回合；i % 3 == 0 时只用一条边。
void searchDetours(Choice& best) {
    int trials = settings.detourTrials;
    for (int i = 0; i < trials && elapsedMs() < 0.85 * budgetMs; ++i) {
        Plan plan;
        int first = i % 4;
        int side = (first < 2 ? 2 : 0) + randomBelow(2);
        plan.count = i == 0 ? 0 : (i % 3 == 0 ? 1 : 2);
        plan.legs[0] = {first, 1 + randomBelow(10)};
        plan.legs[1] = {side, 1 + randomBelow(12)};
        tryDetour(plan, best, randomBelow(4));
    }
}

// =====================================================================================================
// 八、逐层扩展搜索（searchBeam）
// =====================================================================================================
// 动机：L/U 形和随机折线都只能覆盖一部分形状。这里从当前格出发，每回合向三个合法方向（不含掉头）
// 扩展所有“不撞墙、不踩任何轨迹、不自交”的路线，每层只保留 rank 最高的 BEAM_WIDTH 条。
// 任何一条路线一旦踩回己方领地（且此前出过门）就视为封口，立即交给 considerLoop 做泛洪评分。
// 剪枝：
//   - 还没出门却已走了 4 回合（在自己领地里瞎绕）→ 丢弃；
//   - 到达该格后即使立刻回家也来不及（depth + homeTurns >= deadline）→ 丢弃；
//   - 超过终局剩余回合 → 丢弃；
//   - 同一层中，落点与朝向都相同的两条路线只保留 rank 更高的一条。
// 【进阶可调】BEAM_WIDTH 是每层保留的路线数，BEAM_DEPTH 是最多向前看的回合数。
// 调大能保留更多选择，也会增加耗时和固定数组大小。可单独用宽度 12、24、48 换位对照。
// BEAM_POOL 根据宽度和深度自动计算所需空间。两个可调值都应为正整数。
// 实测：宽度 24、权重 0.60/0.90 时训练 20 胜但复核只有 14 胜；改为偏向扫大面积的 1.10/0.15 后，
//       训练 18 胜、复核 19 胜而晋级。宽度 48 反而只有 11 胜。
constexpr int BEAM_WIDTH = 24, BEAM_DEPTH = 30, BEAM_POOL = 1 + 4 * BEAM_WIDTH * BEAM_DEPTH;
// 节点池：0 号是根（当前位置）。每个节点记录落点、到达方向、父节点、累计暴露格数、是否已出门、
// 累计轨迹价值、有向面积（用于估计扫过的区域大小）、以及目前最紧的 deadline。
int beamCell[BEAM_POOL], beamDirection[BEAM_POOL], beamParent[BEAM_POOL], beamDeadline[BEAM_POOL];
int beamArea[BEAM_POOL], beamOutside[BEAM_POOL];
double beamValue[BEAM_POOL];
// 从闭合节点沿父指针倒推整条指令序列，压缩成 Plan，再交给 considerLoop。
void submitBeam(int node, int last, Choice& best) {
    int route[BEAM_DEPTH], length = 0;
    route[length++] = last;
    while (node > 0) {
        route[length++] = beamDirection[node];
        node = beamParent[node];
    }
    Plan plan;
    while (length > 0) {
        int d = route[--length];
        if (plan.count > 0 && plan.legs[plan.count - 1].direction == d) {
            ++plan.legs[plan.count - 1].turns;
        } else {
            if (plan.count >= 16) return;
            plan.legs[plan.count] = {d, 1};
            ++plan.count;
        }
    }
    considerLoop(plan, best);
}
void searchBeam(Choice& best) {
    int start = player[me].cell, remaining = TURNS - turnNumber;
    int current[BEAM_WIDTH], next[BEAM_WIDTH], used = 1, count = 1;
    double priority[BEAM_WIDTH];
    current[0] = 0; beamCell[0] = start; beamDirection[0] = player[me].direction;
    beamOutside[0] = existingTrail.empty() ? 0 : 1;
    beamValue[0] = 0; beamArea[0] = 0; beamDeadline[0] = oldTrailDeadline;
    for (int depth = 1; depth <= min(BEAM_DEPTH, remaining) && count > 0; ++depth) {
        int kept = 0;
        for (int i = 0; i < count; ++i) {
            if ((i & 7) == 0 && elapsedMs() >= 0.92 * budgetMs) return;
            int parent = current[i], from = beamCell[parent];
            for (int d = 0; d < 4; ++d) {
                if (d == (beamDirection[parent] ^ 1)) continue;
                Move step = moves[from][d];
                if (step.last < 0 || trail[step.first] >= 0 || trail[step.last] >= 0) continue;
                // 自交检查：新边的两个格不能与祖先任何一条边的两个格重合。
                bool crossed = false;
                for (int n = parent; n > 0; n = beamParent[n]) {
                    Move prior = moves[beamCell[beamParent[n]]][beamDirection[n]];
                    if (step.first == prior.first || step.first == prior.last ||
                        step.last == prior.first || step.last == prior.last) { crossed = true; break; }
                }
                if (crossed) continue;
                bool outside = beamOutside[parent] > 0;
                int deadline = beamDeadline[parent];
                double value = beamValue[parent];
                bool closed = false;
                for (int part = 0; part < (step.first == step.last ? 1 : 2); ++part) {
                    int k = part == 0 ? step.first : step.last;
                    if (owner[k] == me) {
                        if (outside) { closed = true; break; }
                    } else {
                        outside = true;
                        deadline = min(deadline, enemyTouch[k]);
                        value += scoreOfCell(k);
                    }
                }
                if (closed) { if (deadline > depth && owner[step.last] == me) submitBeam(parent, d, best); continue; }
                if ((!outside && depth >= 4) || depth + homeTurns[step.last] >= deadline ||
                    depth + homeTurns[step.last] > remaining) continue;
                // 有向面积的叉积累加：|area| 越大表示路线扫过的区域越大，通常意味着闭合后围住的格越多。
                int area = beamArea[parent] + (from % SIDE - start % SIDE) * (step.last / SIDE - from / SIDE)
                                           - (from / SIDE - start / SIDE) * (step.last % SIDE - from % SIDE);
                // 【进阶可调】排序分 = 轨迹价值 + 1.10 × |面积| - 0.15 × 回家距离 + 0.02 × min(30, 剩余安全余量)。
                // 面积权重高、回家惩罚低 → 敢于画大圈；反之会收缩成贴身小圈。余量项只作轻微的平安偏好。
                double rank = value + 1.10 * abs(area) - 0.15 * homeTurns[step.last] + 0.02 * min(30, deadline - depth);
                // 下一层的桶按 rank 降序插入；落点 + 朝向相同的节点只留 rank 更高者。
                int pos = kept;
                for (int j = 0; j < kept; ++j) {
                    if (beamCell[next[j]] == step.last && beamDirection[next[j]] == d) { pos = j; break; }
                }
                if (pos < kept && priority[pos] >= rank) continue;
                if (pos == kept && kept == BEAM_WIDTH) {
                    pos = kept - 1;
                    if (priority[pos] >= rank) continue;
                } else if (pos == kept) ++kept;
                int id = used++;
                beamCell[id] = step.last; beamParent[id] = parent; beamDirection[id] = d;
                beamArea[id] = area; beamValue[id] = value; beamDeadline[id] = deadline;
                beamOutside[id] = outside ? 1 : 0;
                while (pos > 0 && priority[pos-1] < rank) {
                    next[pos] = next[pos-1]; priority[pos] = priority[pos-1]; --pos;
                }
                next[pos] = id; priority[pos] = rank;
            }
        }
        for (int j = 0; j < kept; ++j) current[j] = next[j];
        count = kept;
    }
}

// =====================================================================================================
// 九、随机细化、主动换边与一回合总决策
// =====================================================================================================
// 随机细化：一半概率复制当前最佳路线、随机改一段的长度（±4 回合）；另一半概率生成 3~5 段的随机折线
// （最后一段 turns = -1 表示直走到封口）。每条都经过 considerLoop，不会绕过安全检查。
// 耗时上限由 randomTrials 与 budgetMs 共同控制。
void refineLoops(Choice& best) {
    for (int i = 0; i < settings.randomTrials && elapsedMs() < budgetMs; ++i) {
        Plan plan;
        if (best.loop.count && randomBelow(2) == 0) {
            plan = best.loop;
            Leg& leg = plan.legs[randomBelow(plan.count)];
            if (leg.turns < 0) continue;
            leg.turns = max(1, min(SIDE - 1, leg.turns + randomBelow(9) - 4));
        } else {
            plan.count = 3 + randomBelow(3);
            int d = randomBelow(4);
            for (int j = 0; j < plan.count; ++j) {
                plan.legs[j] = {d, j + 1 == plan.count ? -1 : 1 + randomBelow(SIDE - 1)};
                d = (d < 2 ? 2 : 0) + randomBelow(2);
            }
        }
        considerLoop(plan, best);
    }
}


// 主动换边。触发条件：本地最佳圈地评分低于 frontierThreshold、此刻没有暴露纸带、终局还剩 8 回合以上。
// 做法：在己方领地内部 BFS（加速的两格都必须在己方领地内，不能踩任何轨迹），给每个可达边界格打分：
//     【进阶可调】score = 2 × 相邻外部的最高单格价值 - 0.65 × |enemyTouch - 7| - 0.45 × 距离
// 即优先去“旁边值钱、离敌人约 7 回合（不贴脸也不太远）、路近”的边界。第一步若对手下一回合就能碰到则不出发。
// 返回从当前位置迈出的第一步方向；-1 表示不换边。
int frontierMove(double loopRate) {
    if (!existingTrail.empty() || loopRate >= settings.frontierThreshold || TURNS - turnNumber < 8) return -1;
    int start = player[me].cell;
    int distance[CELLS], firstDirection[CELLS], queue[CELLS], begin = 0, end = 0;
    fill(distance, distance + CELLS, UNREACHABLE);
    distance[start] = 0;
    queue[end++] = start;
    double bestScore = -1e12;
    int bestDirection = -1;
    while (begin < end) {
        if ((begin & 127) == 0 && elapsedMs() >= budgetMs) break;
        int k = queue[begin++];
        double outsideValue = 0;
        for (int d = 0; d < 4; ++d) {
            Move step = moves[k][d];
            if (step.last < 0 || trail[step.first] >= 0 || trail[step.last] >= 0) continue;
            if (k == start && (d == (player[me].direction ^ 1) ||
                min(enemyTouch[step.first], enemyTouch[step.last]) <= 1)) continue;
            if (owner[step.first] != me || owner[step.last] != me) {
                outsideValue = max(outsideValue, max(scoreOfCell(step.first), scoreOfCell(step.last)));
            } else if (distance[step.last] == UNREACHABLE) {
                distance[step.last] = distance[k] + 1;
                firstDirection[step.last] = k == start ? d : firstDirection[k];
                queue[end++] = step.last;
            }
        }
        if (outsideValue <= 0 || distance[k] + 4 >= TURNS - turnNumber) continue;
        double score = 2 * outsideValue - 0.65 * abs(enemyTouch[k] - 7) - 0.45 * distance[k];
        if (score > bestScore) {
            bestScore = score;
            bestDirection = k == start ? -1 : firstDirection[k];
        }
    }
    return bestDirection;
}

// ---- 跨回合记忆 ------------------------------------------------------------------------------------
// savedLoop    上回合选中的整条路线。下一回合把第一条 Leg 的长度减一，相当于“已经走了一步”。
// savedEscape  本步切带后已验证的返程指令，逐条弹出执行。
// expectedCell / expectedTurn / savedDeaths 用来确认“上回合的计划确实按预期发生了”：
//   头部落在预测落点、回合号恰好 +1、期间没有阵亡。任何一项不符都放弃旧计划，重新搜索。
Plan savedLoop;
vector<int> savedEscape;
int expectedCell = -1, expectedTurn = -1, savedDeaths = -1;
// 命中/阵亡/封口可能改变地图。只有头部确实落在上一回合预测的位置，才尝试续走。
// 逐条复走返程指令，用本回合的敌情重新核对：不能踩任何轨迹，每段暴露格的敌情必须晚于到家时间。
bool escapeStillSafe() {
    int k = player[me].cell, deadline = oldTrailDeadline, heading = player[me].direction;
    for (int i = 0; i < static_cast<int>(savedEscape.size()) && turnNumber + i < TURNS; ++i) {
        int d = savedEscape[i];
        Move step = moves[k][d];
        if (d == (heading ^ 1) || step.last < 0 || trail[step.first] >= 0 || trail[step.last] >= 0) return false;
        if (owner[step.first] != me) deadline = min(deadline, enemyTouch[step.first]);
        if (owner[step.last] == me) return deadline > i + 1;
        if (owner[step.first] == me) return false;
        deadline = min(deadline, enemyTouch[step.last]);
        k = step.last; heading = d;
    }
    return false;
}
// 一回合的总决策，顺序见文件头。时间预算分配（budgetMs = timeFraction × 时限）：
//   切带搜索 ≤ 25%，规则圈 ≤ 70%，绕墙 ≤ 85%，逐层扩展 ≤ 92%，随机细化 ≤ 100%。
//   后面的阶段总会运行；超时的阶段直接返回当前已有结果，不会拖累输出。
int chooseMove() {
    prepareDistances();
    prepareRows();
    int safeDirection = fallback();
    bool onPlan = expectedCell == player[me].cell && expectedTurn == turnNumber &&
                  savedDeaths == player[me].deaths && !existingTrail.empty();
    // 1. 上回合已决定本步切带并算好了返程 → 核对仍然安全后，直接执行返程的第一条指令。
    if (onPlan && escapeStillSafe()) {
        int d = savedEscape.front();
        savedEscape.erase(savedEscape.begin());
        expectedCell = moves[player[me].cell][d].last;
        expectedTurn = turnNumber + 1;
        return d;
    }
    Choice best;
    // 2. 续走旧圈：第一条 Leg 长度减一，减到 0 就删掉这一段。续走的候选带 1.02 的惯性加成（【进阶可调】），
    //    避免两条评分接近的路线之间来回摇摆。实验里改成 1.24 或 1.55 都明显变差，改成 0.97 也变差。
    if (onPlan && savedLoop.count > 0) {
        if (savedLoop.legs[0].turns > 0 && --savedLoop.legs[0].turns == 0) {
            for (int j = 1; j < savedLoop.count; ++j) savedLoop.legs[j - 1] = savedLoop.legs[j];
            --savedLoop.count;
        }
        if (savedLoop.count) considerLoop(savedLoop, best, 1.02);
    }
    if (ACTIVE_DUEL) searchCuts(best, 0.25 * budgetMs);
    searchLoops(best, 0.70 * budgetMs);
    // 在随机搜索前决定是否值得换边。若随后找到更高分的圈，优先执行新圈。
    int frontier = ACTIVE_DUEL && (best.direction < 0 || best.loop.count) ? frontierMove(best.rate) : -1;
    double previousRate = best.rate;
    if (ACTIVE_DUEL) searchDetours(best);
    if (ACTIVE_DUEL) searchBeam(best);
    refineLoops(best);
    int d = best.direction >= 0 ? best.direction : safeDirection;
    // 只有后面的搜索没有提高评分时才执行换边；换边时清空旧圈，下一回合从新边界重新规划。
    if (frontier >= 0 && best.rate == previousRate && frontier != d) {
        d = frontier;
        best.loop.count = 0;
    }
    // 保存本回合决策供下一回合续走。expectedCell 是按移动表预测的落点（含加速）。
    savedLoop = best.loop;
    savedEscape.swap(best.escape);
    expectedCell = moves[player[me].cell][d].last;
    expectedTurn = turnNumber + 1;
    savedDeaths = player[me].deaths;
    return d;
}
// 通信主循环。INIT 不符合 41×41 双人 600 回合时直接退出（返回 1），避免在错误赛制下乱走。
// 保护区按 3×3 标记。buildMovement 先按全普通格建表，之后若读到 TERRAIN，readTurn 会重建移动表。
// 第 0 回合预算取 min(initLimit, moveLimit)，给进程启动留余量；之后每回合 budgetMs = timeFraction × min(50, moveLimit)。
// stdout 只写 "t DIR" 一行并立即刷新；任何调试信息都应写 stderr。
int main() {
    ios::sync_with_stdio(false);
    cin.tie(nullptr);
    string label;
    int width, height, maxTurns, players;
    if (!(cin >> label >> width >> height >> maxTurns >> players >> me >> moveLimit >> initLimit)) return 0;
    if (label != "INIT" || width != SIDE || height != SIDE || maxTurns != TURNS ||
        players != 2 || me < 0 || me > 1 || moveLimit <= 0 || initLimit <= 0) return 1;
    opponent = 1 - me;
    fill(protectedBy, protectedBy + CELLS, -1);
    for (int i = 0; i < 2; ++i) {
        int id, x, y;
        if (!(cin >> label >> id >> x >> y) || label != "SPAWN" || id < 0 || id >= 2 ||
            x < 0 || x >= SIDE || y < 0 || y >= SIDE) return 1;
        spawn[id] = y * SIDE + x;
        for (int row = max(0, y - 1); row <= min(SIDE - 1, y + 1); ++row)
            for (int col = max(0, x - 1); col <= min(SIDE - 1, x + 1); ++col)
                protectedBy[row * SIDE + col] = id;
    }
    buildMovement();  // 桌面旧协议没有地形层时，用全普通格。
    while (readTurn()) {
        if (turnNumber == 0) computeThreat(spawn[opponent], -1, respawnTouch);   // 对手复活后的触及时间只与地图有关
        // 首回合也使用短预算，给启动留余量。每轮只输出一行并立即刷新。
        int limit = turnNumber == 0 ? min(initLimit, moveLimit) : moveLimit;
        budgetMs = settings.timeFraction * min(50, limit);
        int direction = chooseMove();
        cout << turnNumber << ' ' << DIRECTIONS[direction] << endl;
    }
    return 0;
}
