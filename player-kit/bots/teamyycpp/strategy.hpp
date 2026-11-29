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
    // 对手在领地里可以绕回起点后从背后离开。补上这条保守下界（“无朝向限制的 BFS + 2”），
    // 避免高估安全时间。
    void compute_threat_(int start, int initial_direction, int* touch) {
        compute_touch_(start, initial_direction, touch);
        if (initial_direction >= 0) {
            static int unrestricted_[CELLS];
            compute_touch_(start, -1, unrestricted_);
            for (int k = 0; k < CELLS; ++k) touch[k] = std::min(touch[k], 2 + unrestricted_[k]);
        }
    }
    // 每回合刷新五张表：
    //  - enemy_touch_      ：见 compute_threat_。
    //  - existing_trail_   ：己方现有纸带，让续行与新圈共享同一套安全性判断。
    //  - old_trail_deadline_：己方现有纸带中最早被对手碰到的时间。新圈的 deadline 从它起算，
    //                         续走时不会忘掉旧带。
    //  - enemy_home_turn_  ：对手领地中最早被对手自己碰到的回合 = 它最快能封口的回合。
    //                         切带必须赶在这之前。
    //  - home_turns_       ：从己方领地反向 BFS，穿过任何己方纸带的边都跳过，
    //                         所以它表示“绕开自己纸带回家”的距离。
    // 【移植差异】对手停机时，从它的校准区出发算威胁并整体加上剩余停机回合 restart_in，
    // 避免把“停机中”的对手当成当前位置上的威胁（1.0 无停机，无此分支）。
    void prepare_distances_() {
        if (opp_alive_) {
            compute_threat_(opp_cell_, opp_dir_, enemy_touch_);
        } else {
            compute_touch_(spawn_[opponent_], -1, enemy_touch_);
            for (int k = 0; k < CELLS; ++k) {
                if (enemy_touch_[k] < UNREACHABLE) enemy_touch_[k] += opp_restart_;
            }
        }
        existing_trail_.clear();
        old_trail_deadline_ = enemy_home_turn_ = UNREACHABLE;
        int queue_[CELLS], begin = 0, end = 0;
        std::fill(home_turns_, home_turns_ + CELLS, UNREACHABLE);
        for (int cell = 0; cell < CELLS; ++cell) {
            if (trail_[cell] == seat_) {
                existing_trail_.push_back(cell);
                old_trail_deadline_ = std::min(old_trail_deadline_, enemy_touch_[cell]);
            }
            if (owner_[cell] == opponent_) enemy_home_turn_ = std::min(enemy_home_turn_, enemy_touch_[cell]);
            if (owner_[cell] == seat_ && terrain_[cell] != Wall && trail_[cell] != seat_) {
                home_turns_[cell] = 0;
                queue_[end++] = cell;
            }
        }
        while (begin < end) {
            const int cell = queue_[begin++];
            for (const Incoming& edge : preds_[cell]) {
                const Move step = moves_[edge.from][edge.direction];
                if (home_turns_[edge.from] != UNREACHABLE || trail_[step.first] == seat_ ||
                    trail_[edge.from] == seat_) continue;
                home_turns_[edge.from] = home_turns_[cell] + 1;
                queue_[end++] = edge.from;
            }
        }
    }

    // ================================================================ 真实收益：闭合评分
    // 【移植差异】1.0 用行位图泛洪算“纸带 + 被围格”的加权面值；
    // 真实引擎的计分是 face − edges//3，必须把“围住的面”换算成“分差变化”才能和实际结算一致。
    // 做法与 teamyycpp 相同：临时把候选轮廓标进工作数组 → 调引擎同款 fill_cells 求闭合格
    // → 用解析式增量 diff_after_fill_ 求投影分差。这样候选评分与裁判结算完全一致，
    // 唯一的主观成分是敌方地的倍数 enemy_weight。
    //
    // 单格在“候选评分”里的价值：己方地、墙、敌方保护区都是 0；中立地按地形 1 或 3 分；
    // 敌方地再乘 enemy_weight（取 2 时正好等于一次易手造成的实际分差：对方 -x，我方 +x）。
    double score_of_cell_(int cell) const {
        if (terrain_[cell] == Wall || owner_[cell] == seat_ || protected_[cell] == opponent_) return 0;
        const double points = terrain_[cell] == Triple ? 3.0 : 1.0;
        return owner_[cell] == opponent_ ? points * settings_.enemy_weight : points;
    }
    // 基线分差（每回合算一次）：face − edges//3，与引擎 territory_value 完全一致。
    // 后面所有候选都基于这组数字做增量，省掉整盘重扫。
    void score_baseline_() {
        f0_ = e0_ = f1_ = e1_ = 0;
        for (int k = 0; k < CELLS; ++k) {
            const int o = owner_[k];
            if (o != 0 && o != 1) continue;
            const int v = terrain_[k] == Triple ? 3 : 1;
            const int x = k % SIDE, y = k / SIDE;
            int deg = 0;
            if (y > 0 && owner_[k - SIDE] == o) ++deg;
            if (y < SIDE - 1 && owner_[k + SIDE] == o) ++deg;
            if (x > 0 && owner_[k - 1] == o) ++deg;
            if (x < SIDE - 1 && owner_[k + 1] == o) ++deg;
            if (o == 0) {
                f0_ += v;
                if (protected_[k] != 0) e0_ += 4 - deg;
            } else {
                f1_ += v;
                if (protected_[k] != 1) e1_ += 4 - deg;
            }
        }
        base_diff_ = (f0_ - e0_ / 3) - (f1_ - e1_ / 3);
    }
    // 解析式计算“把 got 闭合进我方领地后”的投影分差。
    // 与“复制局面 → 改 owner → 两次全盘 score → 相减”完全等价，但只扫 got 的邻域，
    // 单候选成本从 O(棋盘) 降到 O(轮廓长度)，这是本 bot 最重要的性能优化。
    int diff_after_fill_(const std::vector<int>& got) {
        const int s = seat_, o = 1 - s;
        std::array<bool, CELLS> mark{};
        for (int k : got) mark[k] = 1;
        long long d_face_me = 0, d_edge_me = 0, d_face_opp = 0, d_edge_opp = 0;
        for (int k : got) {
            const int v = terrain_[k] == Triple ? 3 : 1;
            d_face_me += v;
            if (owner_[k] == s) continue;      // got 不含我方格（fill_cells 保证），防御式跳过
            const int x = k % SIDE, y = k / SIDE;
            int deg = 0;
            if (y > 0) ++deg;
            if (y < SIDE - 1) ++deg;
            if (x > 0) ++deg;
            if (x < SIDE - 1) ++deg;
            const int voidn = 4 - deg;         // 贴地图边：边界外的“地墙”也算暴露边
            d_edge_me += voidn;
            if (y > 0) {
                const int nk = k - SIDE, no = owner_[nk];
                if (no != s && !mark[nk]) d_edge_me += 1;            // 新增我方边
                if (no == s && protected_[nk] != s) d_edge_me -= 1;  // 与原我方格相邻的边消失
            }
            if (y < SIDE - 1) {
                const int nk = k + SIDE, no = owner_[nk];
                if (no != s && !mark[nk]) d_edge_me += 1;
                if (no == s && protected_[nk] != s) d_edge_me -= 1;
            }
            if (x > 0) {
                const int nk = k - 1, no = owner_[nk];
                if (no != s && !mark[nk]) d_edge_me += 1;
                if (no == s && protected_[nk] != s) d_edge_me -= 1;
            }
            if (x < SIDE - 1) {
                const int nk = k + 1, no = owner_[nk];
                if (no != s && !mark[nk]) d_edge_me += 1;
                if (no == s && protected_[nk] != s) d_edge_me -= 1;
            }
            if (owner_[k] == o) {
                d_face_opp -= v;
                d_edge_opp -= voidn;           // 对手失去该边界边的贡献
                if (y > 0) {
                    const int nk = k - SIDE, no = owner_[nk];
                    if (no == o && !mark[nk] && protected_[nk] != o) d_edge_opp += 1;  // 对手新增边
                    if (no != o) d_edge_opp -= 1;                                      // 对手失去边
                }
                if (y < SIDE - 1) {
                    const int nk = k + SIDE, no = owner_[nk];
                    if (no == o && !mark[nk] && protected_[nk] != o) d_edge_opp += 1;
                    if (no != o) d_edge_opp -= 1;
                }
                if (x > 0) {
                    const int nk = k - 1, no = owner_[nk];
                    if (no == o && !mark[nk] && protected_[nk] != o) d_edge_opp += 1;
                    if (no != o) d_edge_opp -= 1;
                }
                if (x < SIDE - 1) {
                    const int nk = k + 1, no = owner_[nk];
                    if (no == o && !mark[nk] && protected_[nk] != o) d_edge_opp += 1;
                    if (no != o) d_edge_opp -= 1;
                }
            }
        }
        const long long me_score = f0_ + d_face_me - (e0_ + d_edge_me) / 3;
        const long long op_score = f1_ + d_face_opp - (e1_ + d_edge_opp) / 3;
        return static_cast<int>(me_score - op_score);
    }
    // 闭合会得到的格：自己的全部轮廓格 + 被围住的格（不含基板缺陷和敌方校准区）。
    // 与 1.0 enclosedGain 的泛洪定义一致：以“己方领地 + 己方轮廓 + 墙”为墙，从棋盘四边泛洪，
    // 到不了的格子全部算被围住。
    void fill_cells_(std::vector<int>& out) {
        const int s = seat_;
        std::fill(fill_seen_.begin(), fill_seen_.end(), false);
        int head = 0, tail = 0;
        for (int k = 0; k < CELLS; ++k) {
            if (owner_[k] == s || trail_[k] == s) continue;
            const int x = k % SIDE, y = k / SIDE;
            if (x == 0 || y == 0 || x == SIDE - 1 || y == SIDE - 1) {
                fill_seen_[k] = true;
                fill_queue_[tail++] = k;
            }
        }
        while (head < tail) {
            const int k = fill_queue_[head++];
            const int cx = k % SIDE, cy = k / SIDE;
            if (cy > 0) {
                const int nk = k - SIDE;
                if (!fill_seen_[nk] && owner_[nk] != s && trail_[nk] != s) { fill_seen_[nk] = true; fill_queue_[tail++] = nk; }
            }
            if (cy < SIDE - 1) {
                const int nk = k + SIDE;
                if (!fill_seen_[nk] && owner_[nk] != s && trail_[nk] != s) { fill_seen_[nk] = true; fill_queue_[tail++] = nk; }
            }
            if (cx > 0) {
                const int nk = k - 1;
                if (!fill_seen_[nk] && owner_[nk] != s && trail_[nk] != s) { fill_seen_[nk] = true; fill_queue_[tail++] = nk; }
            }
            if (cx < SIDE - 1) {
                const int nk = k + 1;
                if (!fill_seen_[nk] && owner_[nk] != s && trail_[nk] != s) { fill_seen_[nk] = true; fill_queue_[tail++] = nk; }
            }
        }
        out.clear();
        for (int k = 0; k < CELLS; ++k) {
            if (owner_[k] == s) continue;          // 本来就是我方
            if (protected_[k] >= 0) continue;      // 校准区不可夺
            if (terrain_[k] == Wall) continue;     // 缺陷格
            if (trail_[k] == s || !fill_seen_[k]) out.push_back(k);
        }
    }
    // 假设 cells 都变成我方轮廓，然后“立刻闭合”能圈到多少价值：
    // 临时把这些格子标成自己的轮廓 -> 调 fill_cells_ -> 再恢复原状（不能污染真实局面）。
    // 返回 (gain, steal, got)：gain 新圈进格子的总分值；steal 其中原本属于对手的分值。
    void closure_gain_(const std::vector<int>& cells, int& gain, int& steal, std::vector<int>& got) {
        std::vector<std::pair<int, int>> saved;
        saved.reserve(cells.size());
        for (int k : cells) {
            saved.emplace_back(k, trail_[k]);
            trail_[k] = seat_;
        }
        fill_cells_(got);
        for (const auto& p : saved) trail_[p.first] = p.second;
        gain = 0;
        steal = 0;
        for (int k : got) {
            if (owner_[k] == seat_ || protected_[k] >= 0) continue;
            const int v = terrain_[k] == Triple ? 3 : 1;
            gain += v;
            if (owner_[k] == opponent_) steal += v;
        }
    }

    // ================================================================ 路线表示、模拟与统一评分
    // 按真实移动规则逐回合模拟一条 Plan，直到它封口（回到己方领地）或失败。
    // 失败包括：掉头、撞墙、踩到任何轮廓（含自己的）、自交、封口当回合又出门。
    // 成功时填充 loop.turns / landing / deadline / new_trail。所有搜索函数最后都调用它，保证规则一致。
    bool simulate_loop_(const Plan& plan, Loop& loop) {
        if (++simulation_id_ == 0) {
            std::fill(visited_stamp_, visited_stamp_ + CELLS, 0u);
            ++simulation_id_;
        }
        int cell = my_cell_, heading = my_dir_;
        bool outside = !existing_trail_.empty();
        loop.turns = 0;
        loop.deadline = old_trail_deadline_;
        loop.new_trail.clear();
        for (int j = 0; j < plan.count; ++j) {
            const Leg leg = plan.legs[j];
            if (leg.direction == (heading ^ 1)) return false;
            const int limit = leg.turns < 0 ? SIDE : leg.turns;
            for (int i = 0; i < limit; ++i) {
                const Move move = moves_[cell][leg.direction];
                if (move.last < 0) return false;
                ++loop.turns;
                const int path[2] = {move.first, move.last};
                const int length = move.first == move.last ? 1 : 2;
                for (int part = 0; part < length; ++part) {
                    const int k = path[part];
                    // 踩敌带会引起复活，交由进攻搜索处理；这里单独评价纯圈地。
                    if (trail_[k] >= 0 || visited_stamp_[k] == simulation_id_) return false;
                    if (owner_[k] == seat_) {
                        if (outside) {
                            // 第一小步已封口、第二步又出门，会形成新轨迹，单圈模型跳过。
                            if (owner_[move.last] != seat_ || trail_[move.last] >= 0) return false;
                            loop.landing = move.last;
                            return true;
                        }
                    } else {
                        outside = true;
                        visited_stamp_[k] = simulation_id_;
                        loop.new_trail.push_back(k);
                        loop.deadline = std::min(loop.deadline, enemy_touch_[k]);
                    }
                }
                cell = move.last;
            }
            heading = leg.direction;
        }
        return false;
    }
