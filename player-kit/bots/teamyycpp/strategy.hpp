#pragma once

#include "bot_sdk.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

// 【怎样读这份文件】
//   建议顺序：act → choose_move_ → consider_loop_（所有候选最终都在这里评分）→ 其余搜索函数。
//
//   act                通信入口。SDK 每回合传入 TurnState，返回 "U"/"D"/"L"/"R" 单字符。
//   refresh_           把 TurnState 的 owner/contour 两层与双方束斑快照搬进本对象的工作数组。
//   choose_move_       一回合的总决策。按下面的顺序收集候选，最后取评分最高的一条：
//                        0. prepare_distances_ / score_baseline_   算威胁时间、回家距离、基线分差
//                        1. 续走上回合的切带返程或圈地路线（续走圈地带 2% 惯性加成）
//                        2. search_cuts_      主动切断对方纸带，必须存在已验证的安全返程
//                        3. search_loops_     枚举 L 形 / U 形规则圈
//                        4. frontier_move_    本地收益太低时，穿过己方领地去更有价值的边界
//                        5. search_detours_   先走 0~2 段直线，再用 BFS 绕墙找回程
//                        6. search_beam_      逐层扩展全部合法指令，保留 24 条候选，闭合后评分
//                        7. refine_loops_     随机扰动最佳路线或随机折线，做最后细化
//                        8. fallback_         以上都没有候选时的保命走法：尽快回家
//
// 【注释标记的含义】
//   【可调】       Settings 中的日常调参字段。改等号右边的默认值，重新编译即可。
//   【进阶可调】   函数内部写死的权重、阈值和常数。先理解数值含义，一次只改一项，
//                  用同一批地图交换出生位做对照，再决定是否保留。
//   【赛制常量】   由赛规决定，不要修改。
//   【运行时数据】 每回合从裁判输入刷新，搜索过程中只读。
//
// 【坐标、方向、编号】
//   格号 k = y * SIDE + x。x 向右增大，y 向下增大，(0,0) 在左上角，中心是 (20,20)。
//   方向下标：0=U(y-1) 1=D(y+1) 2=L(x-1) 3=R(x+1)。相反方向 = d ^ 1，所以 U/D、L/R 两两配对。
//   玩家 1 的出生点是玩家 0 绕中心旋转 180°。代码从不假设“我是 0 号”，seat_ / opponent_ 由 InitState 决定。
//
// 【地形与计分（player-kit 真实引擎语义；本地训练约定见《圈地策略说明.md》§2）】
//   '.' 普通格，占后 1 分。          '*' 关键图形格，占后 3 分（对应 1.0 的 '3' 三分格）。
//   加速区：当前格位于任一加速区时，本回合沿原方向连走两格。两小步分别结算撞头、切带、封口。
//   '#' 墙：不可占领。撞上立即报废（停机 5 回合后在校准区重生）。墙也阻断四连通泛洪。
//   双方校准区 3×3 是保护区（地图 map.base），永远不会易主，评分时按 0 分处理。
//   计分 = face − edges//3：face 是己方全部格的分值和；edges 是己方格中非校准区格的“暴露边”数。
// =====================================================================================================
namespace yygpt {

// 【赛制常量】SIDE、CELLS 来自赛规。CELLS 用来分配棋盘空间，UNREACHABLE 标记搜索不可达（远大于 600 回合即可）。
constexpr int SIDE = 41;
constexpr int CELLS = SIDE * SIDE;
constexpr int TURN_MS = 200;         // 【赛制常量】真实引擎单回合时限（毫秒）。
constexpr int UNREACHABLE = 1000000;

// 方向向量表。DX_ / DY_ / DIRECTIONS_ 的下标一一对应，搜索里用下标运算代替 if / switch。
// 相反方向可通过 direction ^ 1 得到：0↔1（U/D）、2↔3（L/R）。
constexpr int DX_[4] = {0, 0, -1, 1};
constexpr int DY_[4] = {-1, 1, 0, 0};
constexpr char DIRECTIONS_[4] = {'U', 'D', 'L', 'R'};

// 地形枚举。【移植差异】1.0 是 Plain/Triple/Boost/Wall 四类；真实引擎的加速区不属于地形层，
// 由地图的 boost_zones 单独描述（map.move_steps），所以这里只剩三类。
enum Tile { Plain, Triple, Wall };

// =====================================================================================================
// 【可调】struct Settings —— 日常参数。修改默认值后重新编译，一次改一项，用同一批地图交换出生位对照。
// 快速索引：
//   想更激进抢敌地     → enemy_weight         想更早收线或更偏大圈 → loop_overhead
//   想更贴近对手封口   → position_weight      想少在家里来回换边   → frontier_threshold
//   想多看几个切点     → cut_targets          想测随机细化的贡献   → random_trials
//   想测绕墙搜索的贡献 → detour_trials        出现超时想留余量     → time_fraction
// =====================================================================================================
struct Settings {
    // 【可调】搜索使用裁判单步时限的比例，取 0 到 1 之间。200 ms 时限乘该值就是搜索预算。
    // 调低会给读盘、输出与系统调度留出更多时间。
    double time_fraction = 0.78;

    // 【可调】同等地形下，敌方地相对中立地的估值倍数（对应 1.0 的 enemyWeight）。
    // 敌方关键格的候选收益为 3 乘此数。调高更重视抢地；取 2 对应一次易手造成的实际分差变化。
    double enemy_weight = 2.5;

    // 【可调】比较路线时给耗时额外加上的回合数，建议非负（对应 1.0 的 loopOverhead）。
    // 调高更鼓励大圈，调低更偏向短圈。它也会改变圈地和切带的相对吸引力。
    double loop_overhead = 20.0;

    // 【可调】封口点每靠近对手一回合的估值奖励（对应 1.0 的 positionWeight）。
    // 取 0 只按圈地收益计这一项。调高会鼓励往对手方向收线，最终奖励受预计圈地收益封顶。
    double position_weight = 4.0;

    // 【可调】本地圈地评分低于这个门槛时，才考虑从己方领地内部走向另一处边界。
    // 调高更容易换边，取 0 关闭主动换边。
    double frontier_threshold = 1.25;

    // 【可调】每个起手方向最多检查的敌带候选数。取 0 关闭主动切带搜索；
    // 从 8 增至 12 可多看切点，受本阶段时间预算限制。
    int cut_targets = 8;

    // 【可调】每回合随机微调折线路线的尝试上限。取 0 关闭最后的随机细化，规则形状枚举仍会运行。
    // 可减半比较有效收益及耗时。
    int random_trials = 4000;

    // 【可调】每回合尝试多少种出门路线，再按实际地形寻找最短的绕墙回程。取 0 关闭绕墙搜索。
    // 可从默认值减半做换位对照，增加次数也受时间预算限制。
    int detour_trials = 256;

    // 【进阶可调】续走惯性：续走旧路线比新路线多 2% 评分（对应 1.0 chooseMove 里的 bias）。
    // 实验记录：1.24 → 9 胜，1.55 → 2 胜，0.97 → 14 胜，都很敏感，1.02 是尖锐的最优。
    double sticky_bias = 1.02;
};

// 移动表条目：first 是第一个经过的格，last 是回合终点（-1 表示撞墙/越界）。
struct Move { int first, last; };
// 一段沿同一方向走若干回合。turns == -1 表示直走到封口或遇到障碍。
struct Leg { int direction, turns; };
// 一条候选路线 = 若干段首尾相接的 Leg。16 段足够表示 BFS 回程压缩后的任何路线。
struct Plan { Leg legs[16]{}; int count = 0; };
// 一条被模拟过的路线。turns 计方向指令数，landing 是封口回合的最终落点。
// deadline 取沿途所有暴露格中最早的敌方到达时间，必须严格晚于封口。
// new_trail 是模拟出门后实际经过的每一格，包括加速的中间格，供闭合收益计算当墙用。
struct Loop { int turns = 0, landing = -1, deadline = UNREACHABLE; std::vector<int> new_trail; };
// 当前最佳候选。rate 是评分（每回合的估计收益），direction 是本回合要输出的方向，
// loop 保存整条路线供下一回合续走，escape 只在“本步就切带”时保存已验证的返程指令。
struct Choice { double rate = 0; int direction = -1; Plan loop; std::vector<int> escape; };

class Strategy {
public:
    // 构造时读入固定地形、校准区（保护区）、出生点和加速区，并预编译移动表。
    // 【移植差异】1.0 的 init 来自 stdin 的 INIT + SPAWN + 可选 TERRAIN；
    // 真实引擎通过 sdk/cpp 的二进制帧把 InitState（含完整地图 JSON）交给构造函数。
    explicit Strategy(const bot_sdk::InitState& init)
        : init_(init), seat_(init.seat), max_turns_(init.max_turns) {
        opponent_ = 1 - seat_;
        for (int k = 0; k < CELLS; ++k) {
            const char c = init_.map.terrain()[k / SIDE][k % SIDE];
            terrain_[k] = c == '#' ? Wall : (c == '*' ? Triple : Plain);
            owner_[k] = trail_[k] = -1;
        }
        // 【运行时数据】保护区：双方校准区 3×3，永远不可易主（对应 1.0 的 protectedBy）。
        for (int k = 0; k < CELLS; ++k) protected_[k] = -1;
        for (int s = 0; s < 2; ++s) {
            const auto& p = init_.map.calib()[s];
            spawn_[s] = p.y * SIDE + p.x;
            for (int y = p.y - 1; y <= p.y + 1; ++y)
                for (int x = p.x - 1; x <= p.x + 1; ++x)
                    protected_[y * SIDE + x] = s;
        }
        build_movement_();
        // 【移植差异】对手死亡后会在校准区重生（停机 5 回合、方向固定 U/D）。
        // 复活后的威胁只与地图有关，所以整局只算一次 respawn_touch_。
        // 1.0 没有停机延迟，重生发生在出生点，同样是“地图固定”的量。
        compute_touch_(spawn_[opponent_], -1, respawn_touch_);
        // 工作数组先全部置为不可达，后续每回合会被 prepare_distances_ 覆盖。
        std::fill(enemy_touch_, enemy_touch_ + CELLS, UNREACHABLE);
        std::fill(home_turns_, home_turns_ + CELLS, UNREACHABLE);
        std::fill(visited_stamp_, visited_stamp_ + CELLS, 0u);
        std::fill(detour_blocked_, detour_blocked_ + CELLS, 0);
        std::fill(detour_seen_, detour_seen_ + CELLS, 0);
        std::fill(beam_outside_, beam_outside_ + BEAM_POOL, 0);
        f0_ = e0_ = f1_ = e1_ = 0;
        base_diff_ = 0;
    }

    // 通信主循环的每回合入口。SDK 负责读取裁判状态、计时与输出；
    // 这里只做“刷新局面 → 决策 → 返回单字符指令”。
    // 【移植差异】1.0 从 stdin 读 TURN 行、向 stdout 写 "t DIR" 并 flush；
    // 真实引擎由 sdk/cpp/main.cpp 完成二进制帧收发，Strategy 只返回 "U"/"D"/"L"/"R"。
    std::string act(const bot_sdk::TurnState& state) {
        refresh_(state);
        turn_start_ = Clock::now();            // 从“收到回合状态”开始计本回合预算
        budget_ms_ = settings_.time_fraction * TURN_MS;
        const auto& me = state.beams[seat_];
        if (!me.alive) {                       // 停机：返回当前朝向，计划作废
            saved_loop_.count = 0;
            saved_escape_.clear();
            return std::string(1, DIRECTIONS_[my_dir_]);
        }
        const int d = choose_move_();
        return std::string(1, DIRECTIONS_[d]);
    }

private:
    // ================================================================ 局面刷新（代替 1.0 的读盘）
    // 【运行时数据】owner/trail 两层由裁判每回合给出：'.' 无主/无轮廓，'0'/'1' 归属方。
    // 这里搬进一维工作数组，避免在搜索里反复拼接二维字符串。
    void refresh_(const bot_sdk::TurnState& state) {
        turn_number_ = state.turn;
        remaining_ = max_turns_ - turn_number_;
        for (int k = 0; k < CELLS; ++k) {
            const char oc = state.owner[k / SIDE][k % SIDE];
            const char tc = state.contour[k / SIDE][k % SIDE];
            owner_[k] = oc == '.' ? -1 : (oc - '0');
            trail_[k] = tc == '.' ? -1 : (tc - '0');
        }
        const auto& me = state.beams[seat_];
        const auto& op = state.beams[opponent_];
        my_cell_ = me.y * SIDE + me.x;
        my_dir_ = dir_index_(me.dir);
        // 【移植差异】1.0 的 P 行直接给 deaths 计数；真实 SDK 只给 alive / restart_in。
        // 用“停机→存活”的一次跳变累计死亡次数：续行判断要求期间没有阵亡。
        if (!me.alive) {
            if (!dead_) { ++deaths_; dead_ = true; }
        } else {
            dead_ = false;
        }
        my_deaths_ = deaths_;
        opp_cell_ = op.y * SIDE + op.x;
        opp_dir_ = dir_index_(op.dir);
        opp_alive_ = op.alive;
        opp_restart_ = op.restart_in;
        // 对手当前轮廓长度（切带估值 6 + 1.5 × 长度的输入）。
        opp_trail_len_ = 0;
        for (int k = 0; k < CELLS; ++k)
            if (trail_[k] == opponent_) ++opp_trail_len_;
        score_baseline_();
    }

    static int dir_index_(char d) {
        return d == 'U' ? 0 : (d == 'D' ? 1 : (d == 'L' ? 2 : 3));
    }

    // ================================================================ 移动图
    // 一条指令是一回合。first 是第一个经过的格，last 是回合终点。
    // 【移植差异】真实引擎的加速由“当前格”决定（map.move_steps）；1.0 由“进入的格子”决定。
    // 两者都表现为“本回合最多两格”，但判定位置不同，这里按真实规则构建。
    // last == -1 表示会撞墙或越界。first 仍可能有效，因为撞墙前已经经过它。
    int neighbor_(int cell, int direction) const {
        const int x = cell % SIDE + DX_[direction], y = cell / SIDE + DY_[direction];
        return x >= 0 && x < SIDE && y >= 0 && y < SIDE ? y * SIDE + x : -1;
    }
    // 把地形编译成移动表：撞墙 / 越界 → first = -1；当前格为加速格 → last 是再走一格后的落点。
    // 同时建立反向边表 preds_，供 home_turns_ 从“领地”反向 BFS 到每个格子。
    void build_movement_() {
        for (int cell = 0; cell < CELLS; ++cell) {
            for (int d = 0; d < 4; ++d) {
                int first = neighbor_(cell, d);
                if (terrain_[cell] == Wall || first < 0 || terrain_[first] == Wall) first = -1;
                int last = first;
                if (first >= 0 && init_.map.move_steps(cell % SIDE, cell / SIDE) == 2) {
                    last = neighbor_(first, d);
                    if (last >= 0 && terrain_[last] == Wall) last = -1;
                }
                moves_[cell][d] = {first, last};
                if (last >= 0) preds_[last].push_back({cell, d});
            }
        }
    }

    // ================================================================ 计时
    // turn_start_ 在 act() 进入时置位，所以 budget_ms_ 从“收到回合状态”开始算，
    // 不包含上一回合的输出时间。elapsed_ms_() 在所有搜索循环里被周期性检查，
    // 一旦超预算立即返回当前最佳。预算主要防止在极端局面下搜索失控，而非常态约束
    // （实测普通回合 ~13 ms，离 156 ms 预算很远）。
    double elapsed_ms_() const {
        return std::chrono::duration<double, std::milli>(Clock::now() - turn_start_).count();
    }

    // ================================================================ 距离与威胁
    // 这两种距离都以“指令回合”为单位。对手可以在加速途中切带，不必停在目标格。
    // 【运行时数据】每回合由 prepare_distances_ 刷新，搜索过程中只读。
    //   enemy_touch_ ：从对手当前头部出发，最早几回合可以碰到每个格子。
    //   home_turns_  ：从各格到任一己方领地的最短回合数，绕开已有纸带。
    //   enemy_home_turn_  ：对手最早能封口的回合数，主动切带通常要在此之前完成。
    //   old_trail_deadline_：对手最快能切到己方任意一格现有纸带的时间。
    //   existing_trail_    ：本回合开始时己方已经画在外面的全部纸带格。
    // compute_touch_：以 start 为源点做 BFS，边是 moves_（含加速），得到“第 t 回合能碰到哪些格”。
    // touch 同时记录加速的中间格，所以对手即使只是路过也能切到。initial_direction >= 0 时，
    // 第一步不能掉头（掉头会被裁判视为无效并沿用原方向）。这是对手“最早可能到达”的下界估计，
    // 不考虑对手会不会真的这么走，因此是保守的。
    void compute_touch_(int start, int initial_direction, int* touch) {
        int arrival[CELLS], queue_[CELLS], begin = 0, end = 0;
        std::fill(arrival, arrival + CELLS, UNREACHABLE);
        std::fill(touch, touch + CELLS, UNREACHABLE);
        arrival[start] = touch[start] = 0;
        queue_[end++] = start;
        while (begin < end) {
            const int cell = queue_[begin++], t = arrival[cell] + 1;
            for (int d = 0; d < 4; ++d) {
                if (cell == start && initial_direction >= 0 && d == (initial_direction ^ 1)) continue;
                const Move step = moves_[cell][d];
                if (step.first < 0) continue;
                touch[step.first] = std::min(touch[step.first], t);
                if (step.last < 0) continue;
                touch[step.last] = std::min(touch[step.last], t);
                if (arrival[step.last] == UNREACHABLE) {
                    arrival[step.last] = t;
                    queue_[end++] = step.last;
                }
            }
        }
    }
