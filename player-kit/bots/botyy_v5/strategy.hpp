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
// 【赛制常量】束斑报废后停机 5 回合：报废发生在第 T 回合，第 T+4 回合末重启，第 T+5 回合才能移动，
// 所以对手从出生点出发对距离为 r 的格产生威胁的最早回合是 T + 4 + r。切带后的返程校验要用这个真实延迟，
// 旧版按 T + r 算，白白放弃了 4 回合的返程余量。
constexpr int RESTART_DELAY = 4;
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
    // 【调参记录】0.78 → 0.70：真实 C++ 单回合平均 ~10 ms、最慢 ~45 ms，预算几乎从不用满；调低只影响极端局面
    // 的最后一点随机细化，换来超时安全余量（消融实验 50 局与 0.78 完全一致）。
    double time_fraction = 0.70;

    // 【可调】同等地形下，敌方地相对中立地的估值倍数（对应 1.0 的 enemyWeight）。
    // 敌方关键格的候选收益为 3 乘此数。调高更重视抢地；取 2 对应一次易手造成的实际分差变化。
    double enemy_weight = 4.0;

    // 【可调】比较路线时给耗时额外加上的回合数，建议非负（对应 1.0 的 loopOverhead）。
    // 调高更鼓励大圈，调低更偏向短圈。它也会改变圈地和切带的相对吸引力。
    double loop_overhead = 8.5;

    // 【可调】封口点每靠近对手一回合的估值奖励（对应 1.0 的 positionWeight）。
    // 取 0 只按圈地收益计这一项。调高会鼓励往对手方向收线，最终奖励受预计圈地收益封顶。
    double position_weight = 6.0;

    // 【可调】对手远离 / 停机时的"大圈风格"：对手最早需要 far_touch 回合以上才能碰到我的领地时，
    // 本回合改用 far_loop_overhead / far_position_weight（鼓励大圈、不贴对手），对手一靠近就恢复默认。取 0 关闭。
    // 【调参记录】912 局 SPRT（确认集 500 图 + 细测 300 图）：均分差稳定在 +39 左右，胜率 52.5%，
    // 没有达到 +30 Elo 的细测门槛，但方向一致、风险低（只在对手够不着时生效），保留。
    int recovery_turns = 9;
    double recovery_loop_overhead = 9.5;
    int far_touch = 4;
    double far_loop_overhead = 38.1;
    double far_position_weight = 0.0;

    // 【可调】本地圈地评分低于这个门槛时，才考虑从己方领地内部走向另一处边界。
    // 调高更容易换边，取 0 关闭主动换边。
    // 【调参记录】50 局换位对照（对手 = 冻结基线）：1.25 → +17 分差；0.9 → +19；0.75 → +54；0.6 → +86（38 胜 12 负）；
    // 0.45 → +11；0.3 → +5；0（从不换边）→ −102；1.8 → −31；2.5 → −36。
    // 0.6 在未参与调参的 15 张 holdout 图上 +33（17 胜 13 负）、8 张压力图上 +84（10 胜 6 负），五种地图风格均为正。
    // 结论：少换边、但不能不换边 —— 本地还能开出 rate ≥ 0.6 的圈时就继续圈，别把争议区让给对手。
    double frontier_threshold = 0.6;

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
        turn_number_ = state.turn;                 // 裁判的回合号从 1 开始
        remaining_ = max_turns_ - turn_number_ + 1;  // 含本回合在内还能走几步（第 600 回合时为 1）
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
            if (dead_) restart_turn_ = turn_number_;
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
        enemy_near_turn_ = UNREACHABLE;
        int queue_[CELLS], begin = 0, end = 0;
        std::fill(home_turns_, home_turns_ + CELLS, UNREACHABLE);
        for (int cell = 0; cell < CELLS; ++cell) {
            if (trail_[cell] == seat_) {
                existing_trail_.push_back(cell);
                old_trail_deadline_ = std::min(old_trail_deadline_, enemy_touch_[cell]);
            }
            if (owner_[cell] == opponent_) enemy_home_turn_ = std::min(enemy_home_turn_, enemy_touch_[cell]);
            if (owner_[cell] == seat_) enemy_near_turn_ = std::min(enemy_near_turn_, enemy_touch_[cell]);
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
// consider_loop_ —— 所有候选路线的统一评分入口。
    // 返回值：路线能在几回合后封口（失败时返回 UNREACHABLE），search_loops_ 用它给 U 形剪枝。
    // 评分公式（【移植差异】gain 从 1.0 的加权面值换成真实引擎的投影分差）：
    //     advance = enemy_touch_[我的当前格] − enemy_touch_[封口落点]   （> 0 表示封口点比现在更靠近对手）
    //     bonus   = clamp(position_weight × advance, −30% × gain, +60% × gain)
    //     rate    = bias × (gain + bonus) / (turns + loop_overhead)
    // 其中 gain = 投影分差增量 + (enemy_weight − 2) × 抢到的敌地方值，
    // 与 1.0 的“每回合能兑现多少估计分”语义相同，但数值与裁判实际结算一致。
    // 直觉：loop_overhead 越大，长圈的边际成本越低，就越偏向大圈。
    // 例：短圈 4 回合拿 8 分、长圈 14 回合拿 12 分。参数取 20 时 8/24=0.33 < 12/34=0.35，选长圈；
    //     参数取 10 时 8/14=0.57 > 12/24=0.50，选短圈。
    // 硬性安全条件：对手能碰到任何一段暴露轮廓的回合必须晚于封口回合（deadline > turns），
    // 且封口必须在终局前完成。这条线是故意保守的：1.0 实验里允许“多暴露 5 回合”的版本
    // 30 局阵亡 308 次，只赢 6 局。
    int consider_loop_(const Plan& plan, Choice& best, double bias = 1.0) {
        static Loop loop;
        if (!simulate_loop_(plan, loop)) return UNREACHABLE;
        if (loop.turns > remaining_ || loop.deadline <= loop.turns) return loop.turns;
        int gain_raw = 0, steal = 0;
        closure_gain_(loop.new_trail, gain_raw, steal, closure_got_);
        if (gain_raw <= 0) return loop.turns;
        const int diff = diff_after_fill_(closure_got_) - base_diff_;
        const double gain = diff + std::max(0.0, settings_.enemy_weight - 2.0) * steal;
        if (gain <= 0) return loop.turns;
        const int advance = enemy_touch_[my_cell_] - enemy_touch_[loop.landing];
        // 【进阶可调】位置奖励的上下限 -0.30 / +0.60：避免一个离敌人很近的落点让一条几乎没收益的路线胜出。
        const double bonus = std::max(-0.30 * gain, std::min(0.60 * gain, active_.position_weight * advance));
        const double rate = bias * (gain + bonus) / (loop.turns + active_.loop_overhead);
        if (rate > best.rate) {
            best.rate = rate;
            best.direction = plan.legs[0].direction;
            best.loop = plan;
            best.escape.clear();
        }
        return loop.turns;
    }

    // 这一步是否会撞墙或踩到自己的纸带（都是必死）。
    bool hits_own_trail_(Move move) const {
        return move.last < 0 || trail_[move.first] == seat_ || trail_[move.last] == seat_;
    }
    // 保命走法。在不出界、不踩自己纸带、不掉头的方向里，选回家距离最短的一步；
    // 距离相同时选对手最早触及时间更晚的一步（离敌人更远）。全部不可行时沿用当前方向。
    int fallback_() {
        // 三轮逐级放宽（回放实证：旧版只按回家距离选方向，圈地计划失效后会沿着纸带继续贴近对手，被对方一刀切断）：
        //   第 1 轮：落点在领地外时要求 enemy_touch_[k] > home_turns_[k] + 1，即对手在我可能回家封口之前碰不到该格。
        //   第 2 轮：落点在领地外时要求 enemy_touch_ ≥ 3（对手至少 3 回合后才可能到达）。
        //   第 3 轮：原规则，只排除撞墙 / 踩自己纸带 / 掉头。
        // 落点两小步都在己方领地内时，撞头只会判对手报废，所以永远安全。每轮内选回家最近的，平局选对手到达更晚的。
        int best_direction = -1;
        for (int pass = 0; pass < 3 && best_direction < 0; ++pass) {
            int shortest = UNREACHABLE + 1, best_slack = -1;
            for (int d = 0; d < 4; ++d) {
                const Move step = moves_[my_cell_][d];
                if (d == (my_dir_ ^ 1) || hits_own_trail_(step)) continue;
                const int slack = std::min(enemy_touch_[step.first], enemy_touch_[step.last]);
                const bool immune = owner_[step.first] == seat_ && owner_[step.last] == seat_;
                const int distance = home_turns_[step.last];
                if (!immune) {
                    if (pass == 0 && !(slack > distance + 1)) continue;
                    if (pass == 1 && slack < 3) continue;
                }
                if (distance < shortest || (distance == shortest && slack > best_slack)) {
                    best_direction = d;
                    shortest = distance;
                    best_slack = slack;
                }
            }
        }
        return best_direction < 0 ? my_dir_ : best_direction;
    }
    // ================================================================ 主动切带
    // 来路指令也要记录：加速使上一个落点可能相距两格，无法简单反推。
    struct SearchNode { int parent, direction, turns; bool outside; };
    // 从切点落脚处找退路。blocked 包含去程已经画出的纸带；禁止倒车，也不能从加速中途拐弯。
    // 搜索出的最短路不会重复落脚，但加速可能交叉某条中间格，因此还要逐格复查。
    // 两道检查：
    //   1. BFS 最短路：从 start 出发，不踩 blocked、任何轮廓，也不能“第一小步在己方地、第二小步却出了门”。
    //   2. 逐格复走：返程新画的每一格，对手从出生点赶来所需时间 cut_turn + respawn_touch_[k]
    //      必须晚于到家回合 finish，并且路线不能自交（加速的中间格可能与后续落脚点重合）。
    bool find_escape_(int start, int heading, const bool* blocked, int cut_turn, int exposed_until,
                      std::vector<int>& route, double stop_ms) {
        route.clear();
        if (owner_[start] == seat_) return true;
        int parent[CELLS], parent_direction[CELLS], queue_[CELLS];
        std::fill(parent, parent + CELLS, -1);
        int begin = 0, end = 0, goal = -1;
        parent[start] = start;
        queue_[end++] = start;
        while (begin < end && goal < 0) {
            if ((begin & 127) == 0 && elapsed_ms_() >= stop_ms) return false;
            const int cell = queue_[begin++];
            for (int d = 0; d < 4; ++d) {
                const Move step = moves_[cell][d];
                if ((cell == start && d == (heading ^ 1)) || step.last < 0) continue;
                if (parent[step.last] >= 0 || blocked[step.first] || blocked[step.last]) continue;
                if (owner_[step.first] == seat_ && owner_[step.last] != seat_) continue;
                parent[step.last] = cell;
                parent_direction[step.last] = d;
                if (owner_[step.last] == seat_) { goal = step.last; break; }
                queue_[end++] = step.last;
            }
        }
        if (goal < 0) return false;
        for (int k = goal; k != start; k = parent[k]) route.push_back(parent_direction[k]);
        std::reverse(route.begin(), route.end());
        const int finish = cut_turn + static_cast<int>(route.size());
        if (finish > remaining_ || exposed_until <= finish) return false;
        bool drawn[CELLS]{};
        int cell = start;
        for (int d : route) {
            const Move step = moves_[cell][d];
            const int path[2] = {step.first, step.last};
            for (int j = 0; j < (step.first == step.last ? 1 : 2); ++j) {
                const int k = path[j];
                if (drawn[k]) return false;
                if (owner_[k] != seat_) {
                    if (cut_turn + RESTART_DELAY + respawn_touch_[k] <= finish) return false;
                    drawn[k] = true;
                }
            }
            cell = step.last;
        }
        return true;
    }
    // 评估一个候选切点。tree 是按起手方向建立的 BFS 树，from 是切点前一格，direction 是切入方向。
    // cut_turn = 走到切点需要的回合数（含本回合）。流程：
    //   1. 可行性：必须赶在对手封口前（cut_turn <= enemy_home_turn_），且不能让对手先切到己方旧带。
    //      若恰好同回合，只有第一小步就踩到敌带才算成功（对手可能已在第一小步封口）。
    //   2. 估值：【进阶可调】6.0 + 1.5 × 对手轮廓长度。与当前最佳 rate 比较，不够好就直接放弃，省下返程 BFS。
    //   3. 重放去程：把路径每一格画成 blocked；任何暴露格被对手在 cut_turn 之前碰到则放弃。
    //   4. find_escape_ 找返程，失败则放弃。
    //   5. 评分：【进阶可调】value / (cut_turn + 2.0 + 0.35 × 返程长度)。只有 cut_turn == 1（本回合就切）时保存返程指令。
    void consider_cut_(const SearchNode* tree, int from, int direction, int first_direction,
                       Choice& best, double stop_ms) {
        const int cut_turn = tree[from].turns + 1;
        if (cut_turn > enemy_home_turn_ || cut_turn > remaining_ || old_trail_deadline_ <= cut_turn) return;
        // 同回合的第二小步才切到时，对方可能已在第一小步封口。
        if (cut_turn == enemy_home_turn_ && trail_[moves_[from][direction].first] != opponent_) return;
        // 【进阶可调】切带基础估值是 6.0，对手每多一格轮廓再加 1.5。
        // 已找到安全切点却总是选择圈地时，可单独上调基础值。只想多追长轮廓时，上调每格加值。
        const double value = 6.0 + 1.5 * opp_trail_len_;
        if (value / (cut_turn + 2.0) <= best.rate) return;
        std::vector<int> path{direction};
        for (int k = from; k != my_cell_; k = tree[k].parent) path.push_back(tree[k].direction);
        std::reverse(path.begin(), path.end());
        bool blocked[CELLS]{};
        int exposed_until = UNREACHABLE;
        for (int k : existing_trail_) {
            blocked[k] = true;
            exposed_until = std::min(exposed_until, cut_turn + RESTART_DELAY + respawn_touch_[k]);
        }
        int cell = my_cell_;
        bool outside = !existing_trail_.empty();
        for (size_t action = 0; action < path.size(); ++action) {
            const int d = path[action];
            const Move step = moves_[cell][d];
            const int parts[2] = {step.first, step.last};
            for (int i = 0; i < (step.first == step.last ? 1 : 2); ++i) {
                const int k = parts[i];
                if (blocked[k]) return;
                if (owner_[k] == seat_) {
                    // 保守地只考虑一次出击。回家封口后再次出门的路径留给下一回合再规划。
                    if (outside && (action + 1 != path.size() || owner_[step.last] != seat_)) return;
                } else {
                    if (enemy_touch_[k] <= cut_turn) return;
                    outside = blocked[k] = true;
                    exposed_until = std::min(exposed_until, cut_turn + RESTART_DELAY + respawn_touch_[k]);
                }
            }
            cell = step.last;
        }
        std::vector<int> escape;
        if (!find_escape_(cell, direction, blocked, cut_turn, exposed_until, escape, stop_ms)) return;
        // 【进阶可调】返程每多一回合，分母增加 0.35。上调会更偏爱切完能很快回家的路线。
        const double rate = value / (cut_turn + 2.0 + 0.35 * static_cast<int>(escape.size()));
        if (rate > best.rate) {
            best.rate = rate;
            best.direction = first_direction;
            best.loop.count = 0;
            best.escape.clear();
            if (cut_turn == 1) best.escape = escape;
        }
    }
    // 主动切带搜索。对手没有轮廓时直接返回。
    // 对每个合法起手方向做一次 BFS（每个起手最多评估 cut_targets 个切点）。树上不允许掉头、
    // 不允许踩自己纸带、不允许回家封口后再次出门。碰到敌带格的边交给 consider_cut_ 评估。
    // stop_ms 限制总耗时（choose_move_ 给 25% 预算）。
    void search_cuts_(Choice& best, double stop_ms) {
        if (opp_trail_len_ == 0) return;
        const int start = my_cell_;
        // 分起手建立搜索树，同一敌带可从不同方向切入。碰到的第一个敌带格就会触发切带。
        for (int first = 0; first < 4 && elapsed_ms_() < stop_ms; ++first) {
            if (first == (my_dir_ ^ 1)) continue;
            SearchNode tree[CELLS];
            bool seen[CELLS]{};
            int queue_[CELLS], begin = 0, end = 0, checked = 0;
            tree[start] = {start, my_dir_, 0, !existing_trail_.empty()};
            seen[start] = true;
            queue_[end++] = start;
            while (begin < end && checked < settings_.cut_targets) {
                if ((begin & 31) == 0 && elapsed_ms_() >= stop_ms) return;
                const int cell = queue_[begin++];
                for (int d = 0; d < 4; ++d) {
                    if ((cell == start && d != first) || d == (tree[cell].direction ^ 1)) continue;
                    const Move step = moves_[cell][d];
                    if (hits_own_trail_(step)) continue;
                    const int turns = tree[cell].turns + 1;
                    if (turns > enemy_home_turn_ || turns > remaining_) continue;
                    if (trail_[step.first] == opponent_ || trail_[step.last] == opponent_) {
                        consider_cut_(tree, cell, d, first, best, stop_ms);
                        ++checked;
                        continue;
                    }
                    if (seen[step.last]) continue;
                    const bool left = tree[cell].outside || owner_[step.first] != seat_;
                    if ((tree[cell].outside && owner_[step.first] == seat_) ||
                        (left && owner_[step.last] == seat_)) continue;
                    seen[step.last] = true;
                    tree[step.last] = {cell, d, turns, left || owner_[step.last] != seat_};
                    queue_[end++] = step.last;
                }
            }
        }
    }
    // ================================================================ 规则形状圈：L 形与 U 形
    // 先走 a 回合，再拐弯直走到封口（L 形）；或再拐回来（U 形，第三条边与第一条边反向）。
    // a 从 1 到 40 递增，先短后长。closed_straight[first] 记录“这个起手方向直走就能封口”，
    // 避免重复评估。consider_loop_ 返回封口回合，用来限制 U 形侧边长度：
    // 既不能超过终局，也不能撞上已经知道的更短封口。
    void search_loops_(Choice& best, double stop_ms) {
        bool closed_straight[4]{};
        // 交错检查各个起手，先短后长。优先枚举 L 形与 U 形路线，边长单位仍是回合。
        for (int a = 1; a < SIDE && a <= remaining_; ++a) {
            for (int first = 0; first < 4; ++first) {
                if (elapsed_ms_() >= stop_ms) return;
                if (closed_straight[first] || first == (my_dir_ ^ 1)) continue;
                for (int side = first < 2 ? 2 : 0, end = side + 2; side < end; ++side) {
                    Plan plan;
                    plan.legs[0] = {first, a};
                    plan.legs[1] = {side, -1};
                    plan.count = 2;
                    const int closed_at = consider_loop_(plan, best);
                    if (closed_at <= a) { closed_straight[first] = true; break; }
                    plan.count = 3;
                    plan.legs[2] = {first ^ 1, -1};
                    const int max_side = std::min(SIDE - 1, std::min(remaining_ - a - 1, closed_at - a - 1));
                    for (int b = 1; b <= max_side; ++b) {
                        if ((b & 7) == 0 && elapsed_ms_() >= stop_ms) return;
                        plan.legs[1].turns = b;
                        consider_loop_(plan, best);
                    }
                }
            }
        }
    }

    // ================================================================ 随机数（可复现）
    // xorshift32 伪随机数。固定种子，所以同一局面、同一搜索顺序下结果可复现，便于复盘。
    int random_below_(int limit) {
        static uint32_t state = 2463534242u;
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return static_cast<int>(state % static_cast<uint32_t>(limit));
    }

    // ================================================================ 绕墙回程（search_detours_）
    // 动机：规则形状只会走直线，一堵墙就能让整条路线作废。这里先试探 0~2 段直线出门，
    // 再从落点用 BFS 在真实移动图上找最短回家路，自然就会绕过墙和已有纸带。
    // 全局数组用 detour_id_ 做“代次戳”，每次 try_detour_ 自增一次，省去清空整张表。
    // 第一步：重放 plan 的前缀，把经过的外部格标成 detour_blocked_，同时收紧 deadline。
    // 第二步：BFS。扩展条件：不掉头、不踩墙 / 任何轮廓 / 前缀纸带、到达后仍来得及回家
    //         （arrival + home_turns < deadline）。rotation 是四个方向的起始偏移，
    //         让不同尝试以不同顺序探索邻格，增加候选多样性。
    // 第三步：从找到的第一个己方领地格沿 parent 回溯，倒序得到回程方向，再把连续同向的指令
    //         压成一段 Leg，追加到 plan 后交给 consider_loop_ 做完整模拟与评分。
    //         所以绕墙路线的安全性与收益标准和规则圈完全一致。
    void try_detour_(Plan& plan, Choice& best, int rotation) {
        ++detour_id_;
        int cell = my_cell_, heading = my_dir_;
        int spent = 0, deadline = std::min(remaining_ + 1, old_trail_deadline_);
        bool outside = !existing_trail_.empty();
        for (int j = 0; j < plan.count; ++j) {
            const Leg leg = plan.legs[j];
            if (leg.direction == (heading ^ 1)) return;
            for (int i = 0; i < leg.turns; ++i) {
                const Move step = moves_[cell][leg.direction];
                if (step.last < 0) return;
                ++spent;
                for (int part = 0; part < (step.first == step.last ? 1 : 2); ++part) {
                    const int k = part == 0 ? step.first : step.last;
                    if (trail_[k] >= 0 || detour_blocked_[k] == detour_id_) return;
                    if (owner_[k] == seat_) {
                        if (outside) return;
                    } else {
                        outside = true;
                        detour_blocked_[k] = detour_id_;
                        deadline = std::min(deadline, enemy_touch_[k]);
                    }
                }
                cell = step.last;
            }
            heading = leg.direction;
        }
        if (!outside || spent + home_turns_[cell] >= deadline) return;
        int begin = 0, end = 0, goal = -1;
        detour_seen_[cell] = detour_id_;
        detour_length_[cell] = spent;
        detour_direction_[cell] = heading;
        detour_queue_[end++] = cell;
        while (begin < end && goal < 0) {
            const int current = detour_queue_[begin++];
            const int arrival = detour_length_[current] + 1;
            for (int j = 0; j < 4; ++j) {
                const int d = (j + rotation) & 3;
                const Move step = moves_[current][d];
                if (d == (detour_direction_[current] ^ 1) || step.last < 0) continue;
                if (detour_seen_[step.last] == detour_id_ || detour_blocked_[step.first] == detour_id_ ||
                    detour_blocked_[step.last] == detour_id_ || trail_[step.first] >= 0 ||
                    trail_[step.last] >= 0) continue;
                if (arrival + home_turns_[step.last] >= deadline ||
                    (owner_[step.first] == seat_ && owner_[step.last] != seat_)) continue;
                detour_seen_[step.last] = detour_id_;
                detour_parent_[step.last] = current;
                detour_direction_[step.last] = d;
                detour_length_[step.last] = arrival;
                if (owner_[step.last] == seat_) { goal = step.last; break; }
                detour_queue_[end++] = step.last;
            }
        }
        if (goal < 0) return;
        int length = 0;
        for (int k = goal; k != cell; k = detour_parent_[k]) detour_back_[length++] = detour_direction_[k];
        while (length > 0) {
            const int d = detour_back_[--length];
            if (plan.count > 0 && plan.legs[plan.count - 1].direction == d) {
                ++plan.legs[plan.count - 1].turns;
            } else {
                if (plan.count == 16) return;
                plan.legs[plan.count] = {d, 1};
                ++plan.count;
            }
        }
        if (plan.count > 0) consider_loop_(plan, best);
    }
    // 随机生成前缀并调用 try_detour_。i == 0 时不走前缀，直接从当前位置 BFS 回家（纯“绕路收线”）。
    // 【进阶可调】前缀长度：第一条边 1~10 回合，第二条边 1~12 回合；i % 3 == 0 时只用一条边。
    void search_detours_(Choice& best) {
        const int trials = settings_.detour_trials;
        for (int i = 0; i < trials && elapsed_ms_() < 0.85 * budget_ms_; ++i) {
            Plan plan;
            const int first = i % 4;
            const int side = (first < 2 ? 2 : 0) + random_below_(2);
            plan.count = i == 0 ? 0 : (i % 3 == 0 ? 1 : 2);
            plan.legs[0] = {first, 1 + random_below_(10)};
            plan.legs[1] = {side, 1 + random_below_(12)};
            try_detour_(plan, best, random_below_(4));
        }
    }
    // ================================================================ 逐层扩展搜索（search_beam_）
    // 动机：L/U 形和随机折线都只能覆盖一部分形状。这里从当前格出发，每回合向三个合法方向
    // （不含掉头）扩展所有“不撞墙、不踩任何轮廓、不自交”的路线，每层只保留 rank 最高的
    // BEAM_WIDTH 条。任何一条路线一旦踩回己方领地（且此前出过门）就视为封口，
    // 立即交给 consider_loop_ 做泛洪评分。
    // 剪枝：
    //   - 还没出门却已走了 4 回合（在自己领地里瞎绕）→ 丢弃；
    //   - 到达该格后即使立刻回家也来不及（depth + home_turns >= deadline）→ 丢弃；
    //   - 超过终局剩余回合 → 丢弃；
    //   - 同一层中，落点与朝向都相同的两条路线只保留 rank 更高的一条。
    // 【进阶可调】BEAM_WIDTH 是每层保留的路线数，BEAM_DEPTH 是最多向前看的回合数。
    // 调大能保留更多选择，也会增加耗时和固定数组大小。可单独用宽度 12、24、48 换位对照。
    // BEAM_POOL 根据宽度和深度自动计算所需空间。两个可调值都应为正整数。
    // 实测（1.0 原版 30 局换位）：宽度 24、权重 0.60/0.90 时训练 20 胜但复核只有 14 胜；
    //   改为偏向扫大面积的 1.10/0.15 后，训练 18 胜、复核 19 胜而晋级。宽度 48 反而只有 11 胜。
    static constexpr int BEAM_WIDTH = 24, BEAM_DEPTH = 30, BEAM_POOL = 1 + 4 * BEAM_WIDTH * BEAM_DEPTH;
    // 节点池：0 号是根（当前位置）。每个节点记录落点、到达方向、父节点、累计暴露格数、是否已出门、
    // 累计轨迹价值、有向面积（用于估计扫过的区域大小）、以及目前最紧的 deadline。
    // 从闭合节点沿父指针倒推整条指令序列，压缩成 Plan，再交给 consider_loop_。
    void submit_beam_(int node, int last, Choice& best) {
        int route[BEAM_DEPTH], length = 0;
        route[length++] = last;
        while (node > 0) {
            route[length++] = beam_direction_[node];
            node = beam_parent_[node];
        }
        Plan plan;
        while (length > 0) {
            const int d = route[--length];
            if (plan.count > 0 && plan.legs[plan.count - 1].direction == d) {
                ++plan.legs[plan.count - 1].turns;
            } else {
                if (plan.count >= 16) return;
                plan.legs[plan.count] = {d, 1};
                ++plan.count;
            }
        }
        consider_loop_(plan, best);
    }
    void search_beam_(Choice& best) {
        const int start = my_cell_;
        int current[BEAM_WIDTH], next[BEAM_WIDTH], used = 1, count = 1;
        double priority[BEAM_WIDTH];
        current[0] = 0;
        beam_cell_[0] = start;
        beam_direction_[0] = my_dir_;
        beam_outside_[0] = existing_trail_.empty() ? 0 : 1;
        beam_value_[0] = 0;
        beam_area_[0] = 0;
        beam_deadline_[0] = old_trail_deadline_;
        for (int depth = 1; depth <= std::min(BEAM_DEPTH, remaining_) && count > 0; ++depth) {
            int kept = 0;
            for (int i = 0; i < count; ++i) {
                if ((i & 7) == 0 && elapsed_ms_() >= 0.92 * budget_ms_) return;
                const int parent = current[i], from = beam_cell_[parent];
                for (int d = 0; d < 4; ++d) {
                    if (d == (beam_direction_[parent] ^ 1)) continue;
                    const Move step = moves_[from][d];
                    if (step.last < 0 || trail_[step.first] >= 0 || trail_[step.last] >= 0) continue;
                    // 自交检查：新边的两个格不能与祖先任何一条边的两个格重合。
                    bool crossed = false;
                    for (int n = parent; n > 0; n = beam_parent_[n]) {
                        const Move prior = moves_[beam_cell_[beam_parent_[n]]][beam_direction_[n]];
                        if (step.first == prior.first || step.first == prior.last ||
                            step.last == prior.first || step.last == prior.last) { crossed = true; break; }
                    }
                    if (crossed) continue;
                    bool outside = beam_outside_[parent] > 0;
                    int deadline = beam_deadline_[parent];
                    double value = beam_value_[parent];
                    bool closed = false;
                    for (int part = 0; part < (step.first == step.last ? 1 : 2); ++part) {
                        const int k = part == 0 ? step.first : step.last;
                        if (owner_[k] == seat_) {
                            if (outside) { closed = true; break; }
                        } else {
                            outside = true;
                            deadline = std::min(deadline, enemy_touch_[k]);
                            value += score_of_cell_(k);
                        }
                    }
                    if (closed) {
                        if (deadline > depth && owner_[step.last] == seat_) submit_beam_(parent, d, best);
                        continue;
                    }
                    if ((!outside && depth >= 4) || depth + home_turns_[step.last] >= deadline ||
                        depth + home_turns_[step.last] > remaining_) continue;
                    // 有向面积的叉积累加：|area| 越大表示路线扫过的区域越大，通常意味着闭合后围住的格越多。
                    const int area = beam_area_[parent] +
                                     (from % SIDE - start % SIDE) * (step.last / SIDE - from / SIDE) -
                                     (from / SIDE - start / SIDE) * (step.last % SIDE - from % SIDE);
                    // 【进阶可调】排序分 = 轨迹价值 + 1.10 × |面积| - 0.15 × 回家距离 + 0.02 × min(30, 剩余安全余量)。
                    // 面积权重高、回家惩罚低 → 敢于画大圈；反之会收缩成贴身小圈。余量项只作轻微的平安偏好。
                    const double rank = value + 1.10 * std::abs(area) - 0.15 * home_turns_[step.last] +
                                        0.02 * std::min(30, deadline - depth);
                    // 下一层的桶按 rank 降序插入；落点 + 朝向相同的节点只留 rank 更高者。
                    int pos = kept;
                    for (int j = 0; j < kept; ++j) {
                        if (beam_cell_[next[j]] == step.last && beam_direction_[next[j]] == d) { pos = j; break; }
                    }
                    if (pos < kept && priority[pos] >= rank) continue;
                    if (pos == kept && kept == BEAM_WIDTH) {
                        pos = kept - 1;
                        if (priority[pos] >= rank) continue;
                    } else if (pos == kept) {
                        ++kept;
                    }
                    const int id = used++;
                    beam_cell_[id] = step.last;
                    beam_parent_[id] = parent;
                    beam_direction_[id] = d;
                    beam_area_[id] = area;
                    beam_value_[id] = value;
                    beam_deadline_[id] = deadline;
                    beam_outside_[id] = outside ? 1 : 0;
                    while (pos > 0 && priority[pos - 1] < rank) {
                        next[pos] = next[pos - 1];
                        priority[pos] = priority[pos - 1];
                        --pos;
                    }
                    next[pos] = id;
                    priority[pos] = rank;
                }
            }
            for (int j = 0; j < kept; ++j) current[j] = next[j];
            count = kept;
        }
    }
    // ================================================================ 随机细化、主动换边与一回合总决策
    // 随机细化：一半概率复制当前最佳路线、随机改一段的长度（±4 回合）；另一半概率生成 3~5 段的
    // 随机折线（最后一段 turns = -1 表示直走到封口）。每条都经过 consider_loop_，不会绕过安全检查。
    // 耗时上限由 random_trials 与 budget_ms_ 共同控制。
    void refine_loops_(Choice& best) {
        for (int i = 0; i < settings_.random_trials && elapsed_ms_() < budget_ms_; ++i) {
            Plan plan;
            if (best.loop.count && random_below_(2) == 0) {
                plan = best.loop;
                Leg& leg = plan.legs[random_below_(plan.count)];
                if (leg.turns < 0) continue;
                leg.turns = std::max(1, std::min(SIDE - 1, leg.turns + random_below_(9) - 4));
            } else {
                plan.count = 3 + random_below_(3);
                int d = random_below_(4);
                for (int j = 0; j < plan.count; ++j) {
                    plan.legs[j] = {d, j + 1 == plan.count ? -1 : 1 + random_below_(SIDE - 1)};
                    d = (d < 2 ? 2 : 0) + random_below_(2);
                }
            }
            consider_loop_(plan, best);
        }
    }
    // 主动换边。触发条件：本地最佳圈地评分低于 frontier_threshold、此刻没有暴露纸带、终局还剩 8 回合以上。
    // 做法：在己方领地内部 BFS（加速的两格都必须在己方领地内，不能踩任何轮廓），给每个可达边界格打分：
    //     【进阶可调】score = 2 × 相邻外部的最高单格价值 - 0.65 × |enemy_touch_ - 7| - 0.45 × 距离
    // 即优先去“旁边值钱、离敌人约 7 回合（不贴脸也不太远）、路近”的边界。第一步若对手下一回合就能碰到则不出发。
    // 返回从当前位置迈出的第一步方向；-1 表示不换边。
    int frontier_move_(double loop_rate) {
        if (!existing_trail_.empty() || loop_rate >= settings_.frontier_threshold || remaining_ < 8) return -1;
        const int start = my_cell_;
        int distance[CELLS], first_direction[CELLS], queue_[CELLS], begin = 0, end = 0;
        std::fill(distance, distance + CELLS, UNREACHABLE);
        distance[start] = 0;
        queue_[end++] = start;
        double best_score = -1e12;
        int best_direction = -1;
        while (begin < end) {
            if ((begin & 127) == 0 && elapsed_ms_() >= budget_ms_) break;
            const int k = queue_[begin++];
            double outside_value = 0;
            for (int d = 0; d < 4; ++d) {
                const Move step = moves_[k][d];
                if (step.last < 0 || trail_[step.first] >= 0 || trail_[step.last] >= 0) continue;
                if (k == start && (d == (my_dir_ ^ 1) ||
                    std::min(enemy_touch_[step.first], enemy_touch_[step.last]) <= 1)) continue;
                if (owner_[step.first] != seat_ || owner_[step.last] != seat_) {
                    outside_value = std::max(outside_value,
                                             std::max(score_of_cell_(step.first), score_of_cell_(step.last)));
                } else if (distance[step.last] == UNREACHABLE) {
                    distance[step.last] = distance[k] + 1;
                    first_direction[step.last] = k == start ? d : first_direction[k];
                    queue_[end++] = step.last;
                }
            }
            if (outside_value <= 0 || distance[k] + 4 >= remaining_) continue;
            // 【进阶可调】目标边界格评分。
            const double score = 2 * outside_value - 0.65 * std::abs(enemy_touch_[k] - 7) - 0.45 * distance[k];
            if (score > best_score) {
                best_score = score;
                best_direction = k == start ? -1 : first_direction[k];
            }
        }
        return best_direction;
    }

    // ---- 跨回合记忆 ------------------------------------------------------------------------------------
    // saved_loop_    上回合选中的整条路线。下一回合把第一条 Leg 的长度减一，相当于“已经走了一步”。
    // saved_escape_  本步切带后已验证的返程指令，逐条弹出执行。
    // expected_cell_ / expected_turn_ / saved_deaths_ 用来确认“上回合的计划确实按预期发生了”：
    //   头部落在预测落点、回合号恰好 +1、期间没有阵亡。任何一项不符都放弃旧计划，重新搜索。
    // 命中/阵亡/封口可能改变地图。只有头部确实落在上一回合预测的位置，才尝试续走。
    // 逐条复走返程指令，用本回合的敌情重新核对：不能踩任何轮廓，每段暴露格的敌情必须晚于到家时间。
    bool escape_still_safe_() {
        int k = my_cell_, deadline = old_trail_deadline_, heading = my_dir_;
        for (size_t i = 0; i < saved_escape_.size() && turn_number_ + static_cast<int>(i) < max_turns_; ++i) {
            const int d = saved_escape_[i];
            const Move step = moves_[k][d];
            if (d == (heading ^ 1) || step.last < 0 || trail_[step.first] >= 0 || trail_[step.last] >= 0) return false;
            if (owner_[step.first] != seat_) deadline = std::min(deadline, enemy_touch_[step.first]);
            if (owner_[step.last] == seat_) return deadline > static_cast<int>(i) + 1;
            if (owner_[step.first] == seat_) return false;
            deadline = std::min(deadline, enemy_touch_[step.last]);
            k = step.last;
            heading = d;
        }
        return false;
    }

    // 一回合的总决策，顺序见文件头。时间预算分配（budget = time_fraction × 200 ms）：
    //   切带搜索 ≤ 25%，规则圈 ≤ 70%，绕墙 ≤ 85%，逐层扩展 ≤ 92%，随机细化 ≤ 100%。
    //   后面的阶段总会运行；超时的阶段直接返回当前已有结果，不会拖累输出。
    int choose_move_() {
        prepare_distances_();
        // 按局面选风格：对手停机或远离时放大圈；否则用默认参数。只有 consider_loop_ 的两个权重随风格变。
        active_ = settings_;
        if (settings_.far_touch > 0 && (!opp_alive_ || enemy_near_turn_ >= settings_.far_touch)) {
            active_.loop_overhead = settings_.far_loop_overhead;
            active_.position_weight = settings_.far_position_weight;
        }
        if (settings_.recovery_turns > 0 && restart_turn_ >= 0
            && turn_number_ - restart_turn_ <= settings_.recovery_turns) {
            active_.loop_overhead = settings_.recovery_loop_overhead;
        }
        const int safe_direction = fallback_();
        const bool on_plan = expected_cell_ == my_cell_ && expected_turn_ == turn_number_ &&
                             saved_deaths_ == my_deaths_ && !existing_trail_.empty();
        // 1. 上回合已决定本步切带并算好了返程 → 核对仍然安全后，直接执行返程的第一条指令。
        if (on_plan && escape_still_safe_()) {
            const int d = saved_escape_.front();
            saved_escape_.erase(saved_escape_.begin());
            expected_cell_ = moves_[my_cell_][d].last;
            expected_turn_ = turn_number_ + 1;
            return d;
        }
        Choice best;
        // 2. 续走旧圈：第一条 Leg 长度减一，减到 0 就删掉这一段。续走的候选带 1.02 的惯性加成，
        //    避免两条评分接近的路线之间来回摇摆（1.24 / 1.55 / 0.97 实测都明显变差）。
        if (on_plan && saved_loop_.count > 0) {
            if (saved_loop_.legs[0].turns > 0 && --saved_loop_.legs[0].turns == 0) {
                for (int j = 1; j < saved_loop_.count; ++j) saved_loop_.legs[j - 1] = saved_loop_.legs[j];
                --saved_loop_.count;
            }
            if (saved_loop_.count) consider_loop_(saved_loop_, best, settings_.sticky_bias);
        }
        search_cuts_(best, 0.25 * budget_ms_);
        search_loops_(best, 0.70 * budget_ms_);
        // 在随机搜索前决定是否值得换边。若随后找到更高分的圈，优先执行新圈。
        const int frontier = (best.direction < 0 || best.loop.count) ? frontier_move_(best.rate) : -1;
        const double previous_rate = best.rate;
        search_detours_(best);
        search_beam_(best);
        refine_loops_(best);
        int d = best.direction >= 0 ? best.direction : safe_direction;
        // 只有后面的搜索没有提高评分时才执行换边；换边时清空旧圈，下一回合从新边界重新规划。
        if (frontier >= 0 && best.rate == previous_rate && frontier != d) {
            d = frontier;
            best.loop.count = 0;
        }
        // 保存本回合决策供下一回合续走。expected_cell_ 是按移动表预测的落点（含加速）。
        saved_loop_ = best.loop;
        saved_escape_.swap(best.escape);
        expected_cell_ = moves_[my_cell_][d].last;
        expected_turn_ = turn_number_ + 1;
        saved_deaths_ = my_deaths_;
        return d;
    }

    // ================================================================ 成员数据
    Settings settings_;
    Settings active_;                        // 本回合实际使用的参数（见 choose_move_ 开头的风格选择）。
    bot_sdk::InitState init_;               // 固定地图（含地形、校准区、加速区），构造后只读。
    int seat_ = 0, opponent_ = 1;           // 【运行时数据】己方和对方的编号，取 0 或 1。
    int max_turns_ = 600;                   // 【赛制常量】回合上限，来自 InitState。

    Tile terrain_[CELLS]{};                 // 固定地形，独立于领地与轮廓两层，只在构造时更新。
    int owner_[CELLS], trail_[CELLS], protected_[CELLS];  // 领地归属 / 轮廓归属 / 保护区归属。-1 表示无。
    int spawn_[2]{};                        // 出生点格号（校准区中心），也用于推算对手复活后的威胁。

    int turn_number_ = 0, remaining_ = 600;
    int my_cell_ = -1, my_dir_ = 0, my_deaths_ = 0;
    int opp_cell_ = -1, opp_dir_ = 0, opp_trail_len_ = 0;
    bool opp_alive_ = true;
    int opp_restart_ = 0;                   // 【运行时数据】对手剩余停机回合（alive 时恒为 0）。
    int deaths_ = 0;
    bool dead_ = false;
    int restart_turn_ = -1;

    // 【运行时数据】每回合由 prepare_distances_ 刷新，搜索过程中只读。
    int enemy_touch_[CELLS], home_turns_[CELLS], respawn_touch_[CELLS];
    int enemy_home_turn_ = UNREACHABLE, old_trail_deadline_ = UNREACHABLE;
    int enemy_near_turn_ = UNREACHABLE;      // 对手最早能碰到我方领地的回合数（大圈风格的触发条件）。
    std::vector<int> existing_trail_;

    Move moves_[CELLS][4];                  // moves_[格][方向] 由 build_movement_ 预计算，整局不变。
    struct Incoming { int from, direction; };
    std::vector<Incoming> preds_[CELLS];    // 加速边常为单向，回家搜索需要真实的反向边。

    // 基线分差（每回合一次），以及投影分差的增量输入。
    int f0_ = 0, e0_ = 0, f1_ = 0, e1_ = 0, base_diff_ = 0;

    // 搜索数千条候选时，用模拟编号标记新轮廓，省去为每条路线清空整张访问表的开销。
    unsigned visited_stamp_[CELLS]{};
    unsigned simulation_id_ = 0;

    // 跨回合记忆（见 escape_still_safe_ 上方的说明）。
    Plan saved_loop_;
    std::vector<int> saved_escape_;
    int expected_cell_ = -1, expected_turn_ = -1, saved_deaths_ = -1;

    // 计时（见 elapsed_ms_ 上方的说明）。
    using Clock = std::chrono::steady_clock;
    Clock::time_point turn_start_{};
    double budget_ms_ = 0.0;

    // 绕墙搜索的“代次戳”工作数组。
    int detour_id_ = 0;
    int detour_blocked_[CELLS]{}, detour_seen_[CELLS]{}, detour_parent_[CELLS]{}, detour_direction_[CELLS]{};
    int detour_length_[CELLS]{}, detour_queue_[CELLS]{}, detour_back_[CELLS]{};

    // 逐层扩展的节点池（见 search_beam_ 上方的说明）。
    int beam_cell_[BEAM_POOL]{}, beam_direction_[BEAM_POOL]{}, beam_parent_[BEAM_POOL]{};
    int beam_deadline_[BEAM_POOL]{}, beam_area_[BEAM_POOL]{}, beam_outside_[BEAM_POOL]{};
    double beam_value_[BEAM_POOL]{};

    // fill_cells_ 的工作数组（避免每条候选重新分配内存）。
    std::array<bool, CELLS> fill_seen_{};
    std::array<int, CELLS> fill_queue_{};

    // C1：候选评分复用缓冲（避免每条候选 2 次堆分配）。
    std::vector<int> closure_got_;
    std::vector<std::pair<int, int>> closure_saved_;
};

}  // namespace yygpt

using yygpt::Strategy;
