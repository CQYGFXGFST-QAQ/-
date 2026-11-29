// 圈地比赛，41×41 双人盘，共 600 回合。坐标原点在左上，格号 = y * 41 + x。
// 阅读顺序：先看 main 的通信循环，再看 chooseMove，最后看各类路线的评分。
// 想调打法，直接搜 struct Settings。每个【可调】字段旁都写有默认值的含义和试调方向。
// 地形字符集中在 readTerrain。桌面旧裁判只给 OWNER/TRAIL，地形扩展见策略说明。
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>
using namespace std;

// 【赛制常量】SIDE、TURNS 来自赛规。CELLS 用来分配棋盘空间，UNREACHABLE 标记搜索不可达。
constexpr int SIDE = 41, CELLS = SIDE * SIDE, TURNS = 600, UNREACHABLE = 1000000;
#ifdef PAPERBOT_TRAINING_BASELINE
constexpr bool ACTIVE_DUEL = false;
#else
constexpr bool ACTIVE_DUEL = true;
#endif
constexpr int DX[] = {0, 0, -1, 1}, DY[] = {-1, 1, 0, 0};
constexpr char DIRECTIONS[] = "UDLR";  // 相反方向可通过 direction ^ 1 得到。
using Row = uint64_t;                    // 每行只用最低 41 位。
constexpr Row FULL_ROW = (Row(1) << SIDE) - 1;
enum Tile { Plain, Triple, Boost, Wall };
Tile terrain[CELLS];                     // 固定地形，独立于领地与轨迹两层。
int owner[CELLS], trail[CELLS], protectedBy[CELLS]; // -1 表示无归属，否则为玩家编号。
// 【运行时数据】下面的编号、时限、分数和位置由裁判输入，搜索时会随局面更新。
int me, opponent;                        // 己方和对方的编号，取 0 或 1。
int turnNumber, moveLimit, initLimit;     // TURN 编号从 0 起，后两个时限的单位为毫秒。
int spawn[2];                            // 出生点格号，也用于推算对手复活后的威胁。
// score 是 P 行提供的当前领地分数，deaths 用于识别刚复活后的旧计划。
struct Player { int cell, direction, trailLength, score, deaths; };
Player player[2];

// 【调参入口】日常调参改下面 7 项等号右边的数，然后重新编译 code_match.cpp。
// double 可以填小数，int 填整数。注释里的试调值用于一次只改一项的对照实验。
struct Settings {
    // 【可调】搜索时间占比，取大于 0、小于 1 的小数。默认 0.78 × 50 ms = 39 ms。
    // 出现超时可试 0.70（35 ms）。调高给搜索更多时间，留给通信与调度的余量更少。
    double timeFraction = 0.78;

    // 【可调】抢敌方领地的估值倍数。中立三分格估值 3，敌方三分格默认估值 3 × 2.5 = 7.5。
    // 想优先抢地可试 3.0，想优先吃附近空地可试 1.5。取 1 时两者按相同地分估值。
    double enemyWeight = 2.5;

    // 【可调】比较圈地路线时，给每条路线的耗时都加上多少回合。建议从非负数试起。
    // 经常拉长纸带、想早点收线，可把 20 改为 10。小圈过多可试 30，让大圈相对更划算。
    // 它也会改变圈地与切带的相对得分，所以调完既要看封口，也要看是否改去追敌人。
    double loopOverhead = 20.0;

    // 【可调】封口地点每靠近敌人一回合的奖励。默认 4，靠近两回合时先算 +8，再按收益封顶。
    // 想更贴近对手可试 6，想少追人可试 2。取 0 关闭这项位置奖励。
    double positionWeight = 4.0;

    // 【可调】允许从领地内部换边的圈地评分门槛。仅当本地圈地评分严格低于门槛时才考虑换边。
    // 例如当前评分 1.1，默认 1.25 允许换边，改成 1.0 就留在当前边界。调高更容易换边，取 0 关闭。
    double frontierThreshold = 1.25;

    // 【可调】每个合法起手方向最多检查几条切带候选。容易漏掉可行切点可从 8 试到 12。
    // 减至 4 会较早结束检查，取 0 关闭主动切带搜索。增加候选数也受进攻阶段的时限约束。
    int cutTargets = 8;

    // 【可调】每回合随机微调路线的次数上限。可用 2000 与默认 4000 做耗时对照。
    // 提高上限可多试一些不规则圈，前提是还有搜索时间。取 0 关闭随机细化，仍会枚举 L 形和 U 形路线。
    int randomTrials = 4000;
} settings;
chrono::steady_clock::time_point turnStart;
double budgetMs;
double elapsedMs() {
    return chrono::duration<double, milli>(chrono::steady_clock::now() - turnStart).count();
}

// 一条指令是一回合。first 是第一个经过的格，last 是回合终点。
// 普通格 first == last。训练地形约定：进入加速格立即再走一格，每回合最多两格。
// last == -1 表示会撞墙或越界。first 仍可能有效，因为撞墙前已经过它。
struct Move { int first, last; };
Move moves[CELLS][4];
struct Incoming { int from, direction; };
vector<Incoming> predecessors[CELLS];   // 加速边常为单向，回家搜索需要真实的反向边。
int neighbor(int cell, int direction) {
    int x = cell % SIDE + DX[direction], y = cell / SIDE + DY[direction];
    return x >= 0 && x < SIDE && y >= 0 && y < SIDE ? y * SIDE + x : -1;
}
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
bool readTurn() {
    string label;
    if (!(cin >> label)) return false;
    if (label == "TERRAIN") {
        if (!readTerrain() || !(cin >> label)) return false;
    }
    if (label != "TURN" || !(cin >> turnNumber)) return false;
    turnStart = chrono::steady_clock::now();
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

// 这两种距离都以“指令回合”为单位。对手可以在加速途中切带，不必停在目标格。
int enemyTouch[CELLS];   // 从对手当前头部出发，最早几回合可以碰到每个格子。
int homeTurns[CELLS];    // 从各格到任一己方领地的最短回合数，绕开已有纸带。
int enemyHomeTurn;       // 对手最早能封口的回合数，主动切带通常要在此之前完成。
int oldTrailDeadline;    // 对手最快能切到己方任意一格现有纸带的时间。
vector<int> existingTrail;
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

Row fixedWall[SIDE], tripleMask[SIDE], neutralMask[SIDE], rivalMask[SIDE];
double scoreOfCell(int cell) {
    if (terrain[cell] == Wall || owner[cell] == me || protectedBy[cell] == opponent) return 0;
    double points = terrain[cell] == Triple ? 3.0 : 1.0;
    return owner[cell] == opponent ? points * settings.enemyWeight : points;
}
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
// 行位图的泛洪。加速只影响移动，封闭区域仍按上下左右四连通计算。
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
struct Loop {
    // turns 计方向指令数，landing 是封口回合的最终落点。
    // deadline 取沿途所有暴露格中最早的敌方到达时间，必须严格晚于封口。
    int turns = 0, landing = -1, deadline = UNREACHABLE;
    vector<int> newTrail;               // 模拟出门后实际经过的每一格，包括加速的中间格。
};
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
        if (elapsedMs() >= budgetMs) return -1;
        changed = false;
        for (int pass = 0; pass < 2; ++pass) {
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


// 一段沿同一方向走若干回合。turns == -1 表示直走到封口或遇到障碍。
struct Leg { int direction, turns; };
struct Plan {
    Leg legs[16]{};
    int count = 0;
};
struct Choice {
    double rate = 0;                    // 用每回合的估算得分比较不同圈地/截击方案。
    int direction = -1;
    Plan loop;
    vector<int> escape;                 // 本步切带后，已经验证的逐回合返程方向。
};
// 搜索数千条候选时，用模拟编号标记新纸带，省去为每条路线清空整张访问表的开销。
unsigned visitedStamp[CELLS], simulationId;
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
int considerLoop(const Plan& plan, Choice& best, double bias = 1.0) {
    static Loop loop;
    if (!simulateLoop(plan, loop)) return UNREACHABLE;
    if (loop.turns > TURNS - turnNumber || loop.deadline <= loop.turns) return loop.turns;
    double gain = enclosedGain(loop);
    if (gain <= 0) return loop.turns;
    int advance = enemyTouch[player[me].cell] - enemyTouch[loop.landing];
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

bool hitsOwnTrail(Move move) {
    return move.last < 0 || trail[move.first] == me || trail[move.last] == me;
}
// 搜索超时、或所有赚钱路线都不安全时，先保命。优先尽快收线，同距离选离敌人更远的一步。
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

// 从切点落脚处找退路。blocked 包含去程已经画出的纸带；禁止倒车，也不能从加速途中拐弯。
// 搜索出的最短路不会重复落脚，但加速可能交叉某条中间格，因此还要逐格复查。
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

// 来路指令也要记录：加速使上一个落点可能相距两格，无法简单反推。
struct SearchNode { int parent, direction, turns; bool outside; };
// 找到候选切点之后，按父节点还原每条指令（含中间格），把新增纸带画出来，再寻找真实退路。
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
int randomBelow(int limit) {
    static uint32_t state = 2463534242u;
    state ^= state << 13; state ^= state >> 17; state ^= state << 5;
    return static_cast<int>(state % limit);
}
// 先试探一至两条直边，再用广度优先搜索绕墙回家。每个格记录父节点，
// 找到领地后倒推回程，把连续同向的多步压成一段，交给统一的封口模拟与评分。
int detourId, detourBlocked[CELLS], detourSeen[CELLS], detourParent[CELLS], detourDirection[CELLS];
int detourLength[CELLS], detourQueue[CELLS], detourBack[CELLS];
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
void searchDetours(Choice& best) {
    int trials = 256;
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

// 同时保留若干条未封口的路线。每延伸一回合检查加速穿过的两格，
// 排除撞墙、自交和已经来不及回家的路线。封口时仍以四连通泛洪计算真实收益。
constexpr int BEAM_WIDTH = 24, BEAM_DEPTH = 30, BEAM_POOL = 1 + 4 * BEAM_WIDTH * BEAM_DEPTH;
int beamCell[BEAM_POOL], beamDirection[BEAM_POOL], beamParent[BEAM_POOL], beamDeadline[BEAM_POOL];
int beamArea[BEAM_POOL], beamOutside[BEAM_POOL];
double beamValue[BEAM_POOL];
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
                int area = beamArea[parent] + (from % SIDE - start % SIDE) * (step.last / SIDE - from / SIDE)
                                           - (from / SIDE - start / SIDE) * (step.last % SIDE - from % SIDE);
                double rank = value + 1.10 * abs(area) - 0.15 * homeTurns[step.last] + 0.02 * min(30, deadline - depth);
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


// 可安全出击的边界离得远时，穿过己方领地去换边。加速的两格都必须在己方领地。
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

Plan savedLoop;
vector<int> savedEscape;
int expectedCell = -1, expectedTurn = -1, savedDeaths = -1;
// 命中/阵亡/封口可能改变地图。只有头部确实落在上一回合预测的位置，才尝试续走。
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
int chooseMove() {
    prepareDistances();
    prepareRows();
    int safeDirection = fallback();
    bool onPlan = expectedCell == player[me].cell && expectedTurn == turnNumber &&
                  savedDeaths == player[me].deaths && !existingTrail.empty();
    if (onPlan && escapeStillSafe()) {
        int d = savedEscape.front();
        savedEscape.erase(savedEscape.begin());
        expectedCell = moves[player[me].cell][d].last;
        expectedTurn = turnNumber + 1;
        return d;
    }
    Choice best;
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
    if (frontier >= 0 && best.rate == previousRate && frontier != d) {
        d = frontier;
        best.loop.count = 0;
    }
    savedLoop = best.loop;
    savedEscape.swap(best.escape);
    expectedCell = moves[player[me].cell][d].last;
    expectedTurn = turnNumber + 1;
    savedDeaths = player[me].deaths;
    return d;
}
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
        if (turnNumber == 0) computeThreat(spawn[opponent], -1, respawnTouch);
        // 首回合也使用短预算，给启动留余量。每轮只输出一行并立即刷新。
        int limit = turnNumber == 0 ? min(initLimit, moveLimit) : moveLimit;
        budgetMs = settings.timeFraction * min(50, limit);
        int direction = chooseMove();
        cout << turnNumber << ' ' << DIRECTIONS[direction] << endl;
    }
    return 0;
}

