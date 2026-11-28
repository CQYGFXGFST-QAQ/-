#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>
using namespace std;

// Map tuning. Set fixed values here when the judge compiles a single source file.
struct Settings {
    int timeCapMs = 200;
    double timeFraction = 0.90;
    int safetyMargin = -1;       // -1: 0 in a duel, 1 with three or four players
    int maxLeg = 0;              // 0: use the length of each axis
    double loopOverhead = 0;     // 0: half of the shorter side, clamped to [6,20]
    double enemyCellValue = 2.5;
    double positionWeight = 4.0; // value of closing one step nearer the closest opponent
    double frontierRate = 1.25;  // consider repositioning below this loop score
    double cutBase = 6.0;
    double cutPerTrailCell = 1.5;
    int cutTargets = 8;          // per opponent per initial direction
    int refinementTrials = 18000;
} cfg;
const int DX[4] = {0, 0, -1, 1};
const int DY[4] = {-1, 1, 0, 0};
const char DC[4] = {'U', 'D', 'L', 'R'};
const int INF = 1000000000, SIDE = 48, MAXC = SIDE * SIDE;
int W, H, MAX_TURNS, N, ME, MOVE_MS, INIT_MS, turnNo;
int spx[4], spy[4], own[MAXC], trl[MAXC], prot[MAXC], adj[MAXC][4];
struct Player { int x, y, dir, tl, area, deaths; } pl[4];
int hd[MAXC], deE[4][MAXC], deMin[MAXC], Te[4], minDeEx, margin;
double EW, overhead, budget;
vector<int> myTrail;
struct Leg { int d, len; };
chrono::steady_clock::time_point t0;
double elapsedMs() { return chrono::duration<double, milli>(chrono::steady_clock::now() - t0).count(); }
int dirIndex(char c) { return static_cast<int>(string("UDLR").find(c)); }
bool inb(int x, int y) { return x >= 0 && x < W && y >= 0 && y < H; }
int head(int id) { return pl[id].y * W + pl[id].x; }
int axisLimit(int d) {
    int span = (d < 2 ? H : W) - 1;
    return cfg.maxLeg > 0 ? min(cfg.maxLeg, span) : span;
}

bool readBoard(int* board) {
    string token, row;
    if (!(cin >> token)) return false;
    for (int y = 0; y < H; ++y) {
        if (!(cin >> row) || static_cast<int>(row.size()) != W) return false;
        for (int x = 0; x < W; ++x) {
            char c = row[x];
            if (c != '.' && (c < '0' || c >= '0' + N)) return false;
            board[y * W + x] = c == '.' ? -1 : c - '0';
        }
    }
    return true;
}
bool readState() {
    string token;
    if (!(cin >> token)) return false;
    t0 = chrono::steady_clock::now();
    if (!(cin >> turnNo)) return false;
    for (int i = 0; i < N; ++i) {
        int id; char facing; Player q;
        if (!(cin >> token >> id >> q.x >> q.y >> facing >> q.tl >> q.area >> q.deaths)) return false;
        if (id < 0 || id >= N || !inb(q.x, q.y)) return false;
        q.dir = dirIndex(facing);
        pl[id] = q;
    }
    return readBoard(own) && readBoard(trl) && static_cast<bool>(cin >> token);
}
struct Sim {
    int L = 0, nt = 0;
    int landing = -1;
    int tcells[5 * SIDE + 1];
};
static unsigned int stamp[MAXC], generation;
bool simulate(const Leg* legs, int count, Sim& s) {
    if (++generation == 0) { fill(stamp, stamp + MAXC, 0u); ++generation; }
    int k = head(ME), prev = pl[ME].dir;
    bool outside = pl[ME].tl > 0;
    s.L = s.nt = 0;
    for (int j = 0; j < count; ++j) {
        int d = legs[j].d;
        if (d == (prev ^ 1)) return false;
        int length = legs[j].len < 0 ? axisLimit(d) : legs[j].len;
        for (int i = 0; i < length; ++i) {
            k = adj[k][d];
            if (k < 0 || trl[k] >= 0 || stamp[k] == generation) return false;
            ++s.L;
            if (own[k] == ME) {
                if (outside) { s.landing = k; return true; }
            } else {
                outside = true;
                stamp[k] = generation;
                s.tcells[s.nt++] = k;
            }
        }
        prev = d;
    }
    return false;
}
bool pathSafe(const Sim& s) {
    int end = s.L + margin;
    if (minDeEx <= end) return false;
    for (int i = 0; i < s.nt; ++i)
        if (deMin[s.tcells[i]] <= end) return false;
    return true;
}
typedef unsigned long long u64;
u64 rOwnMe[48], rTrlMe[48], rNeuNP[48], rEneNP[48], rFull;
double constGain;  // value of my existing trail cells
inline double cellVal(int k) {
    if (prot[k] != -1 && prot[k] != ME) return 0;
    if (own[k] == ME) return 0;
    return own[k] == -1 ? 1.0 : EW;
}
inline u64 hfill(u64 seed, u64 free) {
    u64 g = seed, p = free;
    g |= p & (g << 1); p &= p << 1;
    g |= p & (g << 2); p &= p << 2;
    g |= p & (g << 4); p &= p << 4;
    g |= p & (g << 8); p &= p << 8;
    g |= p & (g << 16); p &= p << 16;
    g |= p & (g << 32);
    return g;
}
inline u64 hfillR(u64 seed, u64 free) {
    u64 g = seed, p = free;
    g |= p & (g >> 1); p &= p >> 1;
    g |= p & (g >> 2); p &= p >> 2;
    g |= p & (g >> 4); p &= p >> 4;
    g |= p & (g >> 8); p &= p >> 8;
    g |= p & (g >> 16); p &= p >> 16;
    g |= p & (g >> 32);
    return g;
}
void buildRows() {
    rFull = (W == 64) ? ~0ULL : ((1ULL << W) - 1);
    for (int y = 0; y < H; y++) {
        u64 o = 0, t = 0, n = 0, e = 0;
        for (int x = 0; x < W; x++) {
            int k = y * W + x;
            if (own[k] == ME) o |= 1ULL << x;
            if (trl[k] == ME) t |= 1ULL << x;
            if (!(prot[k] != -1 && prot[k] != ME)) {
                if (own[k] == -1) n |= 1ULL << x;
                else if (own[k] != ME) e |= 1ULL << x;
            }
        }
        rOwnMe[y] = o; rTrlMe[y] = t; rNeuNP[y] = n; rEneNP[y] = e;
    }
    constGain = 0;
    for (int k : myTrail) constGain += cellVal(k);
}
// exact weighted gain of completing the sim'd loop (bit-parallel flood fill)
double exactGain(const Sim& s) {
    u64 wall[48], reach[48];
    for (int y = 0; y < H; y++) { wall[y] = rOwnMe[y] | rTrlMe[y]; reach[y] = 0; }
    double g = constGain;
    for (int i = 0; i < s.nt; i++) {
        int k = s.tcells[i];
        wall[k / W] |= 1ULL << (k % W);
        g += cellVal(k);
    }
    u64 edge = 1ULL | (1ULL << (W - 1));
    for (int y = 0; y < H; y++) {
        u64 fr = ~wall[y] & rFull;
        reach[y] = (y == 0 || y == H - 1) ? fr : (fr & edge);
    }
    bool ch = true;
    while (ch) {
        if (elapsedMs() >= budget) return -1.0;
        ch = false;
        for (int y = 0; y < H; y++) {
            u64 fr = ~wall[y] & rFull;
            u64 sd = reach[y] | (fr & ((y > 0 ? reach[y - 1] : 0) | (y < H - 1 ? reach[y + 1] : 0)));
            u64 nr = hfill(sd, fr) | hfillR(sd, fr);
            if (nr != reach[y]) { reach[y] = nr; ch = true; }
        }
        for (int y = H - 1; y >= 0; y--) {
            u64 fr = ~wall[y] & rFull;
            u64 sd = reach[y] | (fr & ((y > 0 ? reach[y - 1] : 0) | (y < H - 1 ? reach[y + 1] : 0)));
            u64 nr = hfill(sd, fr) | hfillR(sd, fr);
            if (nr != reach[y]) { reach[y] = nr; ch = true; }
        }
    }
    for (int y = 0; y < H; y++) {
        u64 enc = ~wall[y] & rFull & ~reach[y];
        if (enc) g += __builtin_popcountll(enc & rNeuNP[y]) + EW * __builtin_popcountll(enc & rEneNP[y]);
    }
    return g;
}

int manhattan(int a, int b) { return abs(a % W - b % W) + abs(a / W - b / W); }

void prepare() {
    int size = W * H;
    int queue[MAXC], front = 0, back = 0;
    myTrail.clear();
    for (int k = 0; k < size; ++k) {
        if (trl[k] == ME) myTrail.push_back(k);
        hd[k] = INF;
        if (own[k] == ME && trl[k] != ME) { hd[k] = 0; queue[back++] = k; }
        deMin[k] = INF;
    }
    while (front < back) {
        int k = queue[front++];
        for (int next : adj[k]) {
            if (next < 0 || hd[next] != INF || trl[next] == ME) continue;
            hd[next] = hd[k] + 1;
            queue[back++] = next;
        }
    }
    for (int e = 0; e < N; ++e) {
        if (e == ME) continue;
        int start = head(e);
        // Ignore obstacles after the first move: an enemy trail may vanish on closure.
        int first[4], count = 0;
        for (int d = 0; d < 4; ++d) {
            int next = adj[start][d];
            if (d != (pl[e].dir ^ 1) && next >= 0 && trl[next] != e) first[count++] = next;
        }
        Te[e] = INF;
        for (int k = 0; k < size; ++k) {
            int t = k == start ? 0 : INF;
            for (int i = 0; i < count; ++i) t = min(t, 1 + manhattan(first[i], k));
            deE[e][k] = t;
            deMin[k] = min(deMin[k], t);
            if (own[k] == e) Te[e] = min(Te[e], t);
        }
    }
    buildRows();
    minDeEx = INF;
    for (int k : myTrail) minDeEx = min(minDeEx, deMin[k]);
}

int fallback() {
    int best = pl[ME].dir >= 0 ? pl[ME].dir : 0, bestHome = INF, bestRoom = -1, bestSlack = -1;
    bool found = false;
    for (int d = 0; d < 4; ++d) {
        int k = adj[head(ME)][d];
        if (d == (pl[ME].dir ^ 1) || k < 0 || trl[k] == ME) continue;
        int room = 0;
        for (int n : adj[k])
            if (n >= 0 && n != head(ME) && trl[n] != ME && own[n] == ME) ++room;
        if (!found || hd[k] < bestHome || (hd[k] == bestHome &&
            (deMin[k] > bestSlack || (deMin[k] == bestSlack && room > bestRoom)))) {
            best = d; bestHome = hd[k]; bestRoom = room; bestSlack = deMin[k]; found = true;
        }
    }
    return best;
}

struct Choice {
    double rate = 0;
    int direction = -1;
    vector<Leg> loop;
    vector<int> escape;
};
vector<Leg> savedLoop;
vector<int> savedEscape;
int expected = -1, savedDeaths = -1, expectedTurn = -1;

// Compares legal loop candidates. Travelling inside territory before departure is allowed.
int considerLoop(const Leg* legs, int n, int remaining, Choice& best, double bias = 1.0) {
    Sim s;
    if (!simulate(legs, n, s)) return INF;
    if (s.L > remaining || !pathSafe(s)) return s.L;
    double gain = exactGain(s);
    if (gain <= 0) return s.L;
    // A closure toward the opponent also puts pressure on their next excursion.
    double positionBonus = 0;
    if (N == 2) {
        int advance = deMin[head(ME)] - deMin[s.landing];
        positionBonus = max(-0.30 * gain, min(0.60 * gain, cfg.positionWeight * advance));
    }
    double rate = bias * (gain + positionBonus) / (s.L + overhead);
    if (rate <= best.rate) return s.L;
    best.rate = rate;
    best.direction = legs[0].d;
    best.loop.assign(legs, legs + n);
    best.escape.clear();
    return s.L;
}

// Re-check the route after a cut against the actual board and all current opponents.
bool canFinishEscape(const vector<int>& route, int remaining) {
    if (route.empty() || pl[ME].tl == 0) return false;
    int k = head(ME), prev = pl[ME].dir, slack = minDeEx;
    for (int i = 0; i < static_cast<int>(route.size()) && i < remaining; ++i) {
        int d = route[i];
        k = adj[k][d];
        if (d == (prev ^ 1) || k < 0 || trl[k] >= 0) return false;
        if (own[k] == ME) return slack > i + 1 + margin;
        slack = min(slack, deMin[k]);
        prev = d;
    }
    return false;
}

struct Cut { int cell, enemy, steps, first; };
struct AttackTree {
    int parentDir[MAXC], depth[MAXC];
};
void collectCuts(int first, int remaining, AttackTree& tree, vector<Cut>& cuts, double until) {
    int start = head(ME), next = adj[start][first];
    if (first == (pl[ME].dir ^ 1) || next < 0 || trl[next] == ME) return;
    int counts[4] = {}, queue[MAXC], front = 0, back = 0;
    bool outside[MAXC];
    fill(tree.depth, tree.depth + W * H, INF);
    tree.depth[start] = 0;
    tree.depth[next] = 1;
    tree.parentDir[next] = first;
    outside[next] = pl[ME].tl > 0 || own[next] != ME;
    queue[back++] = next;
    while (front < back) {
        if ((front & 127) == 0 && elapsedMs() >= until) return;
        int k = queue[front++], steps = tree.depth[k], e = trl[k];
        if (e >= 0 && e != ME) {
            // In duels a cut on the closing tick resolves before the victim captures.
            int latest = Te[e] - (N == 2 ? 0 : 1);
            if (pl[e].tl > 0 && steps <= latest && counts[e] < cfg.cutTargets) {
                cuts.push_back({k, e, steps, first});
                ++counts[e];
            }
            continue; // A different or earlier cut changes the board.
        }
        if (steps >= remaining || (outside[k] && own[k] == ME)) continue;
        for (int d = 0; d < 4; ++d) {
            int n = adj[k][d];
            if (n < 0 || trl[n] == ME || tree.depth[n] != INF) continue;
            tree.depth[n] = steps + 1;
            tree.parentDir[n] = d;
            outside[n] = outside[k] || own[n] != ME;
            queue[back++] = n;
        }
    }
}

// Shortest escape with the entire still-exposed trail blocked. A failed threat
// threshold can only increase the required return time, so retry with that bound.
bool findEscape(int cut, int incoming, const bool* blocked, const int* danger,
                int steps, int remaining, int exposure, vector<int>& route, double until) {
    if (own[cut] == ME) return steps <= remaining;
    int horizon = steps + 1;
    while (horizon <= remaining && exposure > horizon + margin && elapsedMs() < until) {
        int queue[MAXC], parent[MAXC], front = 0, back = 0;
        fill(parent, parent + W * H, -1);
        queue[back++] = cut; parent[cut] = incoming;
        int goal = -1;
        while (front < back && goal < 0) {
            if ((front & 127) == 0 && elapsedMs() >= until) return false;
            int k = queue[front++];
            for (int d = 0; d < 4; ++d) {
                int n = adj[k][d];
                if ((k == cut && d == (incoming ^ 1)) || n < 0 || blocked[n] || parent[n] >= 0) continue;
                if (own[n] != ME && danger[n] <= horizon + margin) continue;
                if (trl[n] >= 0 && trl[n] != ME && trl[n] != trl[cut]) continue;
                parent[n] = d;
                if (own[n] == ME) { goal = n; break; }
                queue[back++] = n;
            }
        }
        if (goal < 0) return false;
        route.clear();
        int slack = exposure;
        for (int k = goal; k != cut; k = adj[k][parent[k] ^ 1]) {
            route.push_back(parent[k]);
            if (own[k] != ME) slack = min(slack, danger[k]);
        }
        int finish = steps + static_cast<int>(route.size());
        if (finish <= remaining && slack > finish + margin) {
            reverse(route.begin(), route.end());
            return true;
        }
        if (finish <= horizon || finish > remaining) return false;
        horizon = finish;
    }
    return false;
}

void considerCut(const Cut& c, const AttackTree& tree, int remaining, Choice& best, double until) {
    const double value = cfg.cutBase + cfg.cutPerTrailCell * pl[c.enemy].tl;
    if (value / (c.steps + 2.0) <= best.rate || minDeEx <= c.steps + margin) return;
    bool blocked[MAXC] = {};
    int danger[MAXC];
    const int spawn = spy[c.enemy] * W + spx[c.enemy];
    for (int k = 0; k < W * H; ++k) {
        danger[k] = c.steps + manhattan(spawn, k);
        for (int o = 0; o < N; ++o)
            if (o != ME && o != c.enemy) danger[k] = min(danger[k], deE[o][k]);
    }
    int exposure = INF;
    for (int k : myTrail) {
        blocked[k] = true;
        exposure = min(exposure, danger[k]);
    }
    for (int k = c.cell; k != head(ME); k = adj[k][tree.parentDir[k] ^ 1]) {
        if (own[k] == ME) continue;
        if (deMin[k] <= c.steps + margin) return;
        blocked[k] = true;
        exposure = min(exposure, danger[k]);
    }
    vector<int> escape;
    if (!findEscape(c.cell, tree.parentDir[c.cell], blocked, danger, c.steps, remaining, exposure, escape, until)) return;
    double rate = value / (c.steps + 2.0 + 0.35 * escape.size());
    if (rate <= best.rate) return;
    best.rate = rate;
    best.direction = c.first;
    best.loop.clear();
    best.escape.clear();
    if (c.steps == 1) best.escape = escape;
}

void searchAttacks(int remaining, Choice& best, double until) {
    bool target = false;
    for (int e = 0; e < N; ++e)
        if (e != ME && pl[e].tl > 0) target = true;
    if (!target || remaining <= 0 || cfg.cutTargets <= 0) return;
    static AttackTree trees[4];
    vector<Cut> cuts;
    for (int d = 0; d < 4 && elapsedMs() < until; ++d)
        collectCuts(d, remaining, trees[d], cuts, until);
    stable_sort(cuts.begin(), cuts.end(), [](const Cut& a, const Cut& b) { return a.steps < b.steps; });
    for (const Cut& c : cuts) {
        if (elapsedMs() >= until) break;
        considerCut(c, trees[c.first], remaining, best, until);
    }
}


void searchLoops(int remaining, Choice& best, double until) {
    // Interleave directions at each length so one long edge cannot monopolize the budget.
    bool closedOnFirst[4] = {};
    int span = max(axisLimit(0), axisLimit(2));
    for (int a = 1; a <= span && a <= remaining; ++a) {
        for (int first = 0; first < 4; ++first) {
            if (elapsedMs() >= until) return;
            if (closedOnFirst[first] || first == (pl[ME].dir ^ 1) || a > axisLimit(first)) continue;
            int x = pl[ME].x + a * DX[first], y = pl[ME].y + a * DY[first];
            if (!inb(x, y)) continue;
            for (int side = first < 2 ? 2 : 0, stop = side + 2; side < stop; ++side) {
                Leg legs[3] = {{first, a}, {side, -1}, {first ^ 1, -1}};
                int closedAt = considerLoop(legs, 2, remaining, best);
                if (closedAt <= a) { closedOnFirst[first] = true; break; }
                // Longer second legs would close at the identical cell.
                int run = min(min(axisLimit(side), remaining - a - 1), closedAt - a - 1);
                for (int b = 1; b <= run; ++b) {
                    if (!inb(x + b * DX[side], y + b * DY[side])) break;
                    if ((b & 7) == 0 && elapsedMs() >= until) return;
                    legs[1].len = b;
                    considerLoop(legs, 3, remaining, best);
                }
            }
        }
    }
}

unsigned randomBelow(unsigned limit) {
    static uint32_t state = 2463534242u;
    state ^= state << 13; state ^= state >> 17; state ^= state << 5;
    return state % limit;
}
void refineLoops(int remaining, Choice& best) {
    for (int i = 0; i < cfg.refinementTrials && elapsedMs() < budget; ++i) {
        Leg legs[5];
        int n;
        if (!best.loop.empty() && randomBelow(2) == 0) {
            n = static_cast<int>(best.loop.size());
            copy(best.loop.begin(), best.loop.end(), legs);
            int j = static_cast<int>(randomBelow(n));
            if (legs[j].len < 0) continue;
            int span = axisLimit(legs[j].d);
            if (span < 1) continue;
            int change = static_cast<int>(randomBelow(9)) - 4;
            if (!change) continue;
            legs[j].len = max(1, min(span, legs[j].len + change));
        } else {
            n = 3 + static_cast<int>(randomBelow(3));
            int d = static_cast<int>(randomBelow(4));
            if (d == (pl[ME].dir ^ 1)) continue;
            for (int j = 0; j < n; ++j) {
                int span = max(1, min(axisLimit(d), remaining));
                legs[j] = {d, j == n - 1 ? -1 : 1 + static_cast<int>(randomBelow(span))};
                d = (d < 2 ? 2 : 0) + static_cast<int>(randomBelow(2));
            }
        }
        considerLoop(legs, n, remaining, best);
    }
}

// Reposition through owned territory when there is little to gain at this boundary.
int frontierMove(int remaining, double loopRate) {
    if (pl[ME].tl != 0 || remaining < 8 || loopRate >= cfg.frontierRate) return -1;
    int start = head(ME);
    int distance[MAXC], first[MAXC], queue[MAXC];
    fill(distance, distance + W * H, INF);
    distance[start] = 0;
    int front = 0, back = 0, bestDir = -1;
    double bestScore = -1000;
    queue[back++] = start;
    while (front < back) {
        int k = queue[front++];
        double outsideValue = 0;
        for (int d = 0; d < 4; ++d) {
            int n = adj[k][d];
            if (n < 0 || trl[n] >= 0) continue;
            if (own[n] != ME) {
                outsideValue = max(outsideValue, cellVal(n));
                continue;
            }
            if (distance[n] != INF || (k == start && (d == (pl[ME].dir ^ 1) || deMin[n] <= 1))) continue;
            distance[n] = distance[k] + 1;
            first[n] = k == start ? d : first[k];
            queue[back++] = n;
        }
        if (outsideValue <= 0 || distance[k] + 4 >= remaining) continue;
        // Work within striking distance, leaving room to close small loops.
        double score = 2 * outsideValue - 0.65 * abs(deMin[k] - 7) - 0.45 * distance[k];
        if (score > bestScore) {
            bestScore = score;
            bestDir = k == start ? -1 : first[k];
        }
    }
    return bestDir;
}

int decide() {
    prepare();
    int remaining = MAX_TURNS - turnNo;
    const bool onPlan = head(ME) == expected && turnNo == expectedTurn &&
                        pl[ME].deaths == savedDeaths && pl[ME].tl > 0;
    int safeMove = fallback();
    Choice best;
    if (onPlan && canFinishEscape(savedEscape, remaining)) {
        int d = savedEscape.front();
        savedEscape.erase(savedEscape.begin());
        expected = adj[head(ME)][d];
        expectedTurn = turnNo + 1;
        return d;
    }
    if (onPlan && !savedLoop.empty()) {
        if (savedLoop.front().len > 0 && --savedLoop.front().len == 0)
            savedLoop.erase(savedLoop.begin());
        if (!savedLoop.empty())
            considerLoop(savedLoop.data(), static_cast<int>(savedLoop.size()), remaining, best, 1.02);
    }
    searchAttacks(remaining, best, budget * 0.25);
    searchLoops(remaining, best, budget * 0.70);
    if (remaining > 1) refineLoops(remaining, best);
    int d = best.direction >= 0 ? best.direction : safeMove;
    if (N == 2 && (best.direction < 0 || !best.loop.empty())) {
        int stage = frontierMove(remaining, best.rate);
        if (stage >= 0 && stage != d) { d = stage; best.loop.clear(); }
    }
    savedLoop.swap(best.loop);
    savedEscape.swap(best.escape);
    expected = adj[head(ME)][d];
    expectedTurn = turnNo + 1;
    savedDeaths = pl[ME].deaths;
    return d;
}

int main() {
    ios::sync_with_stdio(false);
    cin.tie(nullptr);
    string token;
    if (!(cin >> token >> W >> H >> MAX_TURNS >> N >> ME >> MOVE_MS >> INIT_MS)) return 0;
    if (W < 1 || H < 1 || W > SIDE || H > SIDE || N < 2 || N > 4 || ME < 0 || ME >= N) return 1;
    for (int i = 0; i < N; ++i) {
        int id, x, y;
        if (!(cin >> token >> id >> x >> y) || id < 0 || id >= N || !inb(x, y)) return 1;
        spx[id] = x; spy[id] = y;
    }
    fill(prot, prot + W * H, -1);
    for (int i = 0; i < N; ++i)
        for (int y = max(0, spy[i] - 1); y <= min(H - 1, spy[i] + 1); ++y)
            for (int x = max(0, spx[i] - 1); x <= min(W - 1, spx[i] + 1); ++x)
                prot[y * W + x] = i;
    for (int k = 0; k < W * H; ++k)
        for (int d = 0; d < 4; ++d) {
            int x = k % W + DX[d], y = k / W + DY[d];
            adj[k][d] = inb(x, y) ? y * W + x : -1;
        }
    EW = cfg.enemyCellValue;
    margin = cfg.safetyMargin < 0 ? (N > 2 ? 1 : 0) : cfg.safetyMargin;
    overhead = cfg.loopOverhead > 0 ? cfg.loopOverhead : max(6.0, min(20.0, min(W, H) * 0.5));
    budget = min(cfg.timeCapMs, MOVE_MS > 0 ? MOVE_MS : cfg.timeCapMs) * cfg.timeFraction;
    while (readState()) {
        int d = decide();
        cout << turnNo << ' ' << DC[d] << endl;
#ifdef BOT_TIMING
        cerr << "turn " << turnNo << " ms " << elapsedMs() << '\n';
#endif
    }
    return 0;
}

