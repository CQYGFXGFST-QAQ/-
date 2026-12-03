#pragma once

#include "bot_sdk.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

namespace yyglm {

constexpr int SIDE = 41;
constexpr int RESTART_DELAY = 4;
constexpr int CELLS = SIDE * SIDE;
constexpr int TURN_MS = 200;
constexpr int UNREACHABLE = 1000000;

// 格号为 y * SIDE + x。方向按上下、左右成对排列，因此 d ^ 1 总能取到反方向。
constexpr int DX_[4] = {0, 0, -1, 1};
constexpr int DY_[4] = {-1, 1, 0, 0};
constexpr char DIRECTIONS_[4] = {'U', 'D', 'L', 'R'};

enum Tile { Plain, Triple, Wall };

struct Settings {
    // 搜索只使用回合时限的一部分，给读盘、输出和系统调度留出余量。
    double time_fraction = 0.70;

    // 敌地易手同时增加己方得分、减少对手得分。超过 2 的部分会进一步鼓励抢地。
    double enemy_weight = 2.8;

    // 路线评分的分母是封口回合数加此项。调大时，短路线在耗时上的相对优势变小。
    double loop_overhead = 14.0;

    // 封口落点每靠近对手一个移动回合的奖励，最终按本次圈地收益封顶。
    double position_weight = 4.5;

    // 重启后暂时减小评分分母中的固定项，让能尽快封口的路线更有竞争力。
    int recovery_turns = 9;
    double recovery_loop_overhead = 13.0;
    // 对手触及任一己方格至少还要这么多回合时，用下面两项估值，允许花更久扩张。
    int far_touch = 5;
    double far_loop_overhead = 45.0;
    double far_position_weight = 2.0;

    double frontier_threshold = 0.55;

    // 每个首步最多检查的切带候选数。后面的 trials 则限制绕行或随机搜索的尝试次数。
    int cut_targets = 8;

    int random_trials = 4000;

    int detour_trials = 256;

    // 重新验证通过的旧圈地计划有 1% 的评分优势，避免两条近似等价的路线反复换向。
    double sticky_bias = 1.01;
};

// Move 表示一拍指令的结果。普通格起步时 first == last，加速格起步时先经过 first。
struct Move { int first, last; };
// Leg 以指令回合计长度。-1 表示沿这个方向继续试到封口或失败，单段最多试 SIDE 拍。
struct Leg { int direction, turns; };
struct Plan { Leg legs[16]{}; int count = 0; };
// Plan 是待试的指令段。Loop 记录实际走到第一次封口时的耗时、落点和新画的轮廓。
struct Loop { int turns = 0, landing = -1, deadline = UNREACHABLE; std::vector<int> new_trail; };
// 不同搜索共用一个 Choice。direction 是本拍要走的方向，escape 可保存马上切带后的返程。
struct Choice { double rate = 0; int direction = -1; Plan loop; std::vector<int> escape; };

class Strategy {
public:
    explicit Strategy(const bot_sdk::InitState& init) : Strategy(init, true) {}

private:
    Strategy(const bot_sdk::InitState& init, bool evaluate_reply)
        : init_(init), seat_(init.seat), max_turns_(init.max_turns) {
        opponent_ = 1 - seat_;
        for (int k = 0; k < CELLS; ++k) {
            const char c = init_.map.terrain()[k / SIDE][k % SIDE];
            terrain_[k] = c == '#' ? Wall : (c == '*' ? Triple : Plain);
            owner_[k] = trail_[k] = -1;
        }
        for (int k = 0; k < CELLS; ++k) protected_[k] = -1;
        for (int s = 0; s < 2; ++s) {
            const auto& p = init_.map.calib()[s];
            spawn_[s] = p.y * SIDE + p.x;
            for (int y = p.y - 1; y <= p.y + 1; ++y)
                for (int x = p.x - 1; x <= p.x + 1; ++x)
                    protected_[y * SIDE + x] = s;
        }
        // 主策略建一个用对方座位看棋盘的规划器。子规划器只推演这一层，供主策略预测对方首步。
        if (evaluate_reply) {
            auto other_seat = init;
            other_seat.seat = opponent_;
            reply_planner_.reset(new Strategy(other_seat, false));
        }
        build_movement_();
        compute_touch_(spawn_[opponent_], -1, respawn_touch_);
        compute_touch_(spawn_[seat_], -1, respawn_self_touch_);
        std::fill(enemy_touch_, enemy_touch_ + CELLS, UNREACHABLE);
        std::fill(home_turns_, home_turns_ + CELLS, UNREACHABLE);
        std::fill(visited_stamp_, visited_stamp_ + CELLS, 0u);
        std::fill(detour_blocked_, detour_blocked_ + CELLS, 0);
        std::fill(detour_seen_, detour_seen_ + CELLS, 0);
        std::fill(beam_outside_, beam_outside_ + BEAM_POOL, 0);
        f0_ = e0_ = f1_ = e1_ = 0;
        base_diff_ = 0;
    }

public:
    std::string act(const bot_sdk::TurnState& state) {
        refresh_(state);
        turn_start_ = Clock::now();
        budget_ms_ = settings_.time_fraction * TURN_MS;
        if (reply_planner_) {
            // 从对方座位用同一个评分函数搜索。这个方向仅是一个特征，其可信度由本局走法更新。
            const int reply = dir_index_(reply_planner_->act(state)[0]);
            update_motion_(state, reply);
        } else {
            budget_ms_ = std::min(budget_ms_, 40.0);
        }
        const auto& me = state.beams[seat_];
        if (!me.alive) {
            saved_loop_.count = 0;
            saved_escape_.clear();
            return std::string(1, DIRECTIONS_[my_dir_]);
        }
        // 先选能完成的圈地或切带路线，再检查本拍交锋。改走后，旧路线假定的下一落点也随之失效。
        const int planned = choose_move_();
        const int d = tactical_move_(planned);
        if (d != planned) {
            saved_loop_.count = 0;
            saved_escape_.clear();
        }
        return std::string(1, DIRECTIONS_[d]);
    }

private:
    void refresh_(const bot_sdk::TurnState& state) {
        turn_number_ = state.turn;
        remaining_ = max_turns_ - turn_number_ + 1;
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
        opp_trail_len_ = 0;
        for (int k = 0; k < CELLS; ++k)
            if (trail_[k] == opponent_) ++opp_trail_len_;
        score_baseline_();
    }

    static int dir_index_(char d) {
        return d == 'U' ? 0 : (d == 'D' ? 1 : (d == 'L' ? 2 : 3));
    }

    int neighbor_(int cell, int direction) const {
        const int x = cell % SIDE + DX_[direction], y = cell / SIDE + DY_[direction];
        return x >= 0 && x < SIDE && y >= 0 && y < SIDE ? y * SIDE + x : -1;
    }
    void build_movement_() {
        // 一条指令对应一条边。first 是第一小步，last 是最终落点，preds_ 存反向边供回家搜索。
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

    double elapsed_ms_() const {
        return std::chrono::duration<double, std::milli>(Clock::now() - turn_start_).count();
    }

    // 按指令回合做 BFS，加速移动的中间格也可能切带。
    void compute_touch_(int start, int initial_direction, int* touch) {
        int arrival[CELLS], queue_[CELLS], begin = 0, end = 0;
        std::fill(arrival, arrival + CELLS, UNREACHABLE);
        std::fill(touch, touch + CELLS, UNREACHABLE);
        // arrival 只记录能停下并发出下一条指令的格子。touch 同时记录加速时扫过的中间格。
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
    void compute_threat_(int start, int initial_direction, int* touch) {
        compute_touch_(start, initial_direction, touch);
        if (initial_direction >= 0) {
            static int unrestricted_[CELLS];
            compute_touch_(start, -1, unrestricted_);
            for (int k = 0; k < CELLS; ++k) touch[k] = std::min(touch[k], 2 + unrestricted_[k]);
        }
    }
    // 对方的轮廓会挡住它自己。触及领地后才能穿过旧轮廓，因此同一格分封口前后两种状态。
    void trail_threat_() {
        struct Node { int cell, turns; bool closed; };
        Node queue[2 * CELLS];
        bool seen[2][CELLS]{};
        int head = 0, tail = 1;
        queue[0] = {opp_cell_, 0, false};
        seen[0][opp_cell_] = true;
        for (int k = 0; k < CELLS; ++k) enemy_touch_[k] = 6 + respawn_touch_[k];
        enemy_touch_[opp_cell_] = 0;
        while (head < tail) {
            const Node n = queue[head++];
            for (int d = 0; d < 4; ++d) {
                if (n.turns == 0 && d == (opp_dir_ ^ 1)) continue;
                const Move step = moves_[n.cell][d];
                if (step.first < 0 || (!n.closed && trail_[step.first] == opponent_)) continue;
                const int t = n.turns + 1;
                enemy_touch_[step.first] = std::min(enemy_touch_[step.first], t);
                bool closed = n.closed || owner_[step.first] == opponent_;
                if (step.last < 0 || (!closed && trail_[step.last] == opponent_)) continue;
                enemy_touch_[step.last] = std::min(enemy_touch_[step.last], t);
                closed = closed || owner_[step.last] == opponent_;
                if (!seen[closed][step.last]) {
                    seen[closed][step.last] = true;
                    queue[tail++] = {step.last, t, closed};
                }
            }
        }
    }

    // 同时维护对手碰到每格的最早时间和己方绕开已有轮廓的返家距离。
    void prepare_distances_() {
        if (opp_alive_ && opp_trail_len_ > 0) {
            trail_threat_();
        } else if (opp_alive_) {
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

    double score_of_cell_(int cell) const {
        if (terrain_[cell] == Wall || owner_[cell] == seat_ || protected_[cell] == opponent_) return 0;
        const double points = terrain_[cell] == Triple ? 3.0 : 1.0;
        return owner_[cell] == opponent_ ? points * settings_.enemy_weight : points;
    }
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
        // f 为面值总和，e 为计入周长成本的露边数。始终先记 0 号减 1 号，评估某一方时再换符号。
        base_diff_ = (f0_ - e0_ / 3) - (f1_ - e1_ / 3);
    }
    // 增量计算面值与露边变化，从当前座位计算封口前后的分差。
    int diff_after_fill_(const std::vector<int>& got) {
        const int s = seat_, o = 1 - s;
        std::array<bool, CELLS> mark{};
        // 相邻两格本次一起易手时，中间的边成为内部边。先标完整集合，后面逐边结算才与顺序无关。
        for (int k : got) mark[k] = 1;
        long long d_face_me = 0, d_edge_me = 0, d_face_opp = 0, d_edge_opp = 0;
        for (int k : got) {
            const int v = terrain_[k] == Triple ? 3 : 1;
            d_face_me += v;
            if (owner_[k] == s) continue;
            const int x = k % SIDE, y = k / SIDE;
            int deg = 0;
            if (y > 0) ++deg;
            if (y < SIDE - 1) ++deg;
            if (x > 0) ++deg;
            if (x < SIDE - 1) ++deg;
            const int voidn = 4 - deg;
            d_edge_me += voidn;
            if (y > 0) {
                const int nk = k - SIDE, no = owner_[nk];
                if (no != s && !mark[nk]) d_edge_me += 1;
                if (no == s && protected_[nk] != s) d_edge_me -= 1;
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
                d_edge_opp -= voidn;
                if (y > 0) {
                    const int nk = k - SIDE, no = owner_[nk];
                    if (no == o && !mark[nk] && protected_[nk] != o) d_edge_opp += 1;
                    if (no != o) d_edge_opp -= 1;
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
        const long long me_score = (s == 0 ? f0_ : f1_) + d_face_me - ((s == 0 ? e0_ : e1_) + d_edge_me) / 3;
        const long long op_score = (s == 0 ? f1_ : f0_) + d_face_opp - ((s == 0 ? e1_ : e0_) + d_edge_opp) / 3;
        return static_cast<int>(me_score - op_score);
    }
    // 以己方领地与轮廓为阻挡，从地图边界泛洪，计算闭合后的新增格。
    void fill_cells_(int s, const int* owner, const int* trail, std::vector<int>& out) {
        std::fill(fill_seen_.begin(), fill_seen_.end(), false);
        int head = 0, tail = 0;
        for (int k = 0; k < CELLS; ++k) {
            if (owner[k] == s || trail[k] == s) continue;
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
                if (!fill_seen_[nk] && owner[nk] != s && trail[nk] != s) { fill_seen_[nk] = true; fill_queue_[tail++] = nk; }
            }
            if (cy < SIDE - 1) {
                const int nk = k + SIDE;
                if (!fill_seen_[nk] && owner[nk] != s && trail[nk] != s) { fill_seen_[nk] = true; fill_queue_[tail++] = nk; }
            }
            if (cx > 0) {
                const int nk = k - 1;
                if (!fill_seen_[nk] && owner[nk] != s && trail[nk] != s) { fill_seen_[nk] = true; fill_queue_[tail++] = nk; }
            }
            if (cx < SIDE - 1) {
                const int nk = k + 1;
                if (!fill_seen_[nk] && owner[nk] != s && trail[nk] != s) { fill_seen_[nk] = true; fill_queue_[tail++] = nk; }
            }
        }
        out.clear();
        for (int k = 0; k < CELLS; ++k) {
            if (owner[k] == s) continue;
            if (protected_[k] >= 0) continue;
            if (terrain_[k] == Wall) continue;
            if (trail[k] == s || !fill_seen_[k]) out.push_back(k);
        }
    }
    void closure_gain_(const std::vector<int>& cells, int& gain, int& steal, std::vector<int>& got) {
        // 在当前棋盘上临时补画未来轮廓，与已画轮廓一起做泛洪。试完恢复，以便在同一局面试下一条。
        std::vector<std::pair<int, int>> saved;
        saved.reserve(cells.size());
        for (int k : cells) {
            saved.emplace_back(k, trail_[k]);
            trail_[k] = seat_;
        }
        fill_cells_(seat_, owner_, trail_, got);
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

    bool simulate_loop_(const Plan& plan, Loop& loop) {
        // 每条候选路线单独标记经过的轮廓格，避免自切。deadline 取所有暴露格中最早可能被切的回合。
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
                    if (trail_[k] >= 0 || visited_stamp_[k] == simulation_id_) return false;
                    if (owner_[k] == seat_) {
                        if (outside) {
                            if (owner_[move.last] != seat_ || trail_[move.last] >= 0) return false;
                            // 即使第一小步已碰到家，也用整拍的最终落点计算后续拦截距离。上方检查要求它仍在家。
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
    uint32_t rng_state_ = 2463534242u;

    // 每局从同一组先验开始。特征描述动作本身，交换座位或旋转地图后含义相同。
    enum MotionFeature { Straight, OutsideStraight, EnterOwn, CloseTrail, TouchOurTrail,
                         ApproachHome, ApproachUs, SafeExit, BestReply, GainOpportunity, RateOpportunity, RepeatDirection, FeatureCount };
    using Features = std::array<double, FeatureCount>;
    std::unique_ptr<Strategy> reply_planner_;
    // 保存每个首步能实现的最高即时收益和最高单位时间收益。它们描述棋盘上的机会。
    std::array<double, 4> route_gain_{}, route_rate_{};
    std::array<bool, CELLS> projected_claim_{};
    int projected_turns_ = UNREACHABLE, projected_landing_ = -1;
    double projected_swing_ = 0;
    int exposed_value_ = 0;
    std::vector<int> attack_line_;
    Features weights_{0.6, 0.4, 0.0, 0.2, 2.4, 0.3, 0.0, 0.5, 1.4, 0.45, 0.65, 0.7};
    std::array<Features, 4> features_{};
    std::array<double, 4> probability_{};
    std::array<int, 4> next_cell_{};
    bool has_observation_ = false;
    struct Visit { int context = -1; std::array<int,4> actions{}; };
    std::array<Visit, CELLS * 4> visits_{};
    int previous_visit_ = -1;
    int raw_touch_[CELLS]{}, reply_touch_[4][CELLS]{}, old_deadline_[4]{};
    bool has_races_ = false;

    void update_motion_(const bot_sdk::TurnState& state, int reply) {
        // 用上一回合的动作概率与本回合实测落点做一次多分类逻辑回归更新。
        // 停机、重生和无法解释的落点都跳过，避免把它们当成主动转向。
        if (has_observation_ && opp_alive_ && next_cell_[opp_dir_] == opp_cell_) {
            if (previous_visit_ >= 0) ++visits_[previous_visit_].actions[opp_dir_];
            for (int i = 0; i < FeatureCount; ++i) {
                // 实际走法比上拍预测更符合某特征，该特征的权重就上调。方向概率用于算上拍的特征期望。
                double expected = 0;
                for (int d = 0; d < 4; ++d) expected += probability_[d] * features_[d][i];
                weights_[i] = std::clamp(weights_[i] + 0.07 * (features_[opp_dir_][i] - expected), -5.0, 5.0);
            }
        }
        has_observation_ = false;
        probability_.fill(0);
        next_cell_.fill(-1);
        if (!opp_alive_) return;

        // 自对方领地反向搜索，得到每种候选动作对返家路程的影响。
        int home[CELLS], queue[CELLS], head = 0, tail = 0;
        std::fill_n(home, CELLS, UNREACHABLE);
        for (int k = 0; k < CELLS; ++k) {
            if (owner_[k] == opponent_) { home[k] = 0; queue[tail++] = k; }
        }
        while (head < tail) {
            const int k = queue[head++];
            for (auto edge : preds_[k]) {
                if (home[edge.from] != UNREACHABLE) continue;
                home[edge.from] = home[k] + 1;
                queue[tail++] = edge.from;
            }
        }
        int my_touch[CELLS];
        if (state.beams[seat_].alive) compute_touch_(my_cell_, my_dir_, my_touch);
        else std::copy_n(respawn_self_touch_, CELLS, my_touch);
        // 只有局部领地、轮廓与交锋距离相近时，才复用本局之前在同一岔路的选择。
        previous_visit_ = 4 * opp_cell_ + opp_dir_;
        Visit& visit = visits_[previous_visit_];
        int context = std::min(3, my_touch[opp_cell_] / 4);
        for (int d = 0; d < 4; ++d) {
            int k = moves_[opp_cell_][d].first;
            int type = k < 0 ? 0 : (1 + (owner_[k] + 1) * 3 + trail_[k] + 1);
            context = 11 * context + type;
        }
        if (visit.context != context) { visit.context = context; visit.actions.fill(0); }
        int visit_count = 0;
        for (int count : visit.actions) visit_count += count;
        double max_gain = *std::max_element(reply_planner_->route_gain_.begin(), reply_planner_->route_gain_.end());
        double max_rate = *std::max_element(reply_planner_->route_rate_.begin(), reply_planner_->route_rate_.end());
        double total = 0;
        for (int d = 0; d < 4; ++d) {
            const Move m = moves_[opp_cell_][d];
            if (d == (opp_dir_ ^ 1) || m.last < 0) continue;
            // 加速第一小步若封口，旧轮廓会在第二小步之前被清除。
            const bool home_first = owner_[m.first] == opponent_;
            if (trail_[m.first] == opponent_ || (!home_first && trail_[m.last] == opponent_)) continue;
            const bool returns = home_first || owner_[m.last] == opponent_;
            int exits = 0;
            for (int e = 0; e < 4; ++e) {
                const Move next = moves_[m.last][e];
                if (e != (d ^ 1) && next.last >= 0 &&
                    (returns || (trail_[next.first] != opponent_ && trail_[next.last] != opponent_))) ++exits;
            }
            Features& f = features_[d];
            f[Straight] = d == opp_dir_;
            f[OutsideStraight] = d == opp_dir_ && opp_trail_len_ > 0;
            f[EnterOwn] = owner_[m.last] == opponent_;
            f[CloseTrail] = returns && opp_trail_len_ > 0;
            f[TouchOurTrail] = trail_[m.first] == seat_ || trail_[m.last] == seat_;
            f[ApproachHome] = std::clamp(home[opp_cell_] - home[m.last], -2, 2);
            f[ApproachUs] = std::clamp(my_touch[opp_cell_] - my_touch[m.last], -2, 2);
            f[SafeExit] = exits > 0;
            f[BestReply] = d == reply;
            f[RepeatDirection] = static_cast<double>(visit.actions[d]) / (visit_count + 1);
            f[GainOpportunity] = reply_planner_->route_gain_[d] / std::max(1.0, max_gain);
            f[RateOpportunity] = reply_planner_->route_rate_[d] / std::max(0.1, max_rate);
            double logit = 0;
            for (int i = 0; i < FeatureCount; ++i) logit += weights_[i] * f[i];
            probability_[d] = std::exp(std::clamp(logit, -16.0, 16.0));
            next_cell_[d] = m.last;
            total += probability_[d];
        }
        if (total == 0) return;
        for (double& p : probability_) p /= total;
        has_observation_ = true;
    }

    void refine_threat_() {
        has_races_ = false;
        if (!has_observation_) return;
        // 以概率最高的方向推演一步。接近五五开时按原先的最短到达时间作最坏情况规划。
        const int d = static_cast<int>(std::max_element(probability_.begin(), probability_.end()) - probability_.begin());
        const double confidence = probability_[d];
        if (confidence < 0.58) return;
        // 每种应手各保留一张可达时间表。圈地评分会检查次可能的转向能否赶在封口前切带。
        std::copy_n(enemy_touch_, CELLS, raw_touch_);
        for (int e = 0; e < 4; ++e) {
            if (probability_[e] <= 0) continue;
            const Move response = moves_[opp_cell_][e];
            compute_threat_(response.last, e, reply_touch_[e]);
            for (int k = 0; k < CELLS; ++k) {
                int time = (k == response.first || k == response.last) ? 1 : 1 + reply_touch_[e][k];
                reply_touch_[e][k] = std::max(raw_touch_[k], time);
            }
            old_deadline_[e] = UNREACHABLE;
            for (int k : existing_trail_) old_deadline_[e] = std::min(old_deadline_[e], reply_touch_[e][k]);
        }
        // 主方向只有限度地放宽最早到达时间。各备选方向的完整时间表留给 exposure_risk_ 单独计风险。
        has_races_ = true;
        const int allowance = confidence >= 0.80 ? 4 : 2;
        for (int k = 0; k < CELLS; ++k) {
            const int revised = reply_touch_[d][k];
            enemy_touch_[k] = std::clamp(revised, enemy_touch_[k], enemy_touch_[k] + allowance);
        }
        old_trail_deadline_ = UNREACHABLE;
        for (int k : existing_trail_) old_trail_deadline_ = std::min(old_trail_deadline_, enemy_touch_[k]);
    }

    // 枚举双方本回合的可选指令。第一小步若封口，第二小步必须使用封口后的领地和轮廓。
    struct DuelBoard {
        int cell[2], heading[2], owners[CELLS], trails[CELLS];
        bool outside[2];
    };

    DuelBoard current_board_() const {
        DuelBoard board;
        board.cell[seat_] = my_cell_;
        board.cell[opponent_] = opp_cell_;
        board.heading[seat_] = my_dir_;
        board.heading[opponent_] = opp_dir_;
        board.outside[seat_] = !existing_trail_.empty();
        board.outside[opponent_] = opp_trail_len_ > 0;
        std::copy_n(owner_, CELLS, board.owners);
        std::copy_n(trail_, CELLS, board.trails);
        return board;
    }

    std::array<bool, 2> duel_(DuelBoard& board, int my_move, int their_move, bool carry_forward) {
        auto& cell = board.cell;
        auto& direction = board.heading;
        auto& owners = board.owners;
        auto& trails = board.trails;
        auto& outside = board.outside;
        direction[seat_] = my_move;
        direction[opponent_] = their_move;
        std::array<bool, 2> down{};
        int steps[2];
        for (int s = 0; s < 2; ++s)
            steps[s] = init_.map.move_steps(cell[s] % SIDE, cell[s] / SIDE);
        for (int part = 1; part <= std::max(steps[0], steps[1]); ++part) {
            int target[2] = {cell[0], cell[1]};
            bool moving[2]{};
            for (int s = 0; s < 2; ++s) {
                if (down[s] || steps[s] < part) continue;
                target[s] = moves_[cell[s]][direction[s]].first;
                if (target[s] < 0) down[s] = true;
                else moving[s] = true;
            }
            if (moving[0] && moving[1] && (target[0] == target[1] ||
                    (target[0] == cell[1] && target[1] == cell[0]))) {
                for (int s = 0; s < 2; ++s) {
                    down[s] = owners[target[s]] != s;
                    moving[s] = !down[s];
                }
            }
            for (int s = 0; s < 2; ++s) {
                if (!moving[s]) continue;
                cell[s] = target[s];
                if (trails[cell[s]] >= 0) down[trails[cell[s]]] = true;
            }
            // 只问这一拍谁会停机时，到最后小步判完切带就够了。还要推演下一拍时才需要完整的收尾棋盘。
            if (!carry_forward && (part == 2 || (steps[0] == 1 && steps[1] == 1))) break;
            bool close[2]{};
            for (int s = 0; s < 2; ++s) {
                if (!moving[s] || down[s]) continue;
                if (owners[cell[s]] == s) close[s] = outside[s];
                else { trails[cell[s]] = s; outside[s] = true; }
            }
            if (close[0] || close[1]) {
                // 双方同时封口时，重叠的候选格保持原归属。
                std::array<unsigned char, CELLS> claim{};
                std::vector<int> captured;
                for (int s = 0; s < 2; ++s) {
                    if (!close[s]) continue;
                    outside[s] = false;
                    fill_cells_(s, owners, trails, captured);
                    for (int k : captured) claim[k] |= 1u << s;
                }
                for (int k = 0; k < CELLS; ++k) {
                    if (claim[k] == 1) owners[k] = 0;
                    if (claim[k] == 2) owners[k] = 1;
                    if (trails[k] >= 0 && close[trails[k]]) trails[k] = -1;
                }
            }
        }
        if (carry_forward && !down[0] && !down[1]) {
            for (int s = 0; s < 2; ++s) {
                if (owners[cell[s]] != s) { trails[cell[s]] = s; outside[s] = true; }
            }
        }
        return down;
    }

    double outcome_value_(const std::array<bool, 2>& down) const {
        if (down[seat_]) return -1.8;
        return down[opponent_] ? 1.0 : 0.0;
    }

    // 下一回合采取对所有合法应手最稳健的方向。只有确实能逼出切带或避免必死路线才改变本拍决策。
    double next_duel_value_(const DuelBoard& board) {
        double best = -1.8;
        for (int d = 0; d < 4; ++d) {
            if (d == (board.heading[seat_] ^ 1) || moves_[board.cell[seat_]][d].last < 0) continue;
            double worst = 1.0;
            for (int e = 0; e < 4; ++e) {
                if (e == (board.heading[opponent_] ^ 1)) continue;
                DuelBoard next = board;
                worst = std::min(worst, outcome_value_(duel_(next, d, e, false)));
                if (worst <= best) break;
            }
            best = std::max(best, worst);
            if (best == 1.0) break;
        }
        return best;
    }


    int tactical_move_(int planned) {
        if (!has_observation_) return planned;
        // 双方最多各走两格。相距较远且本拍都碰不到对方轮廓时，按圈地计划走。
        bool contact = std::abs(my_cell_ % SIDE - opp_cell_ % SIDE) +
                       std::abs(my_cell_ / SIDE - opp_cell_ / SIDE) <= 4;
        for (int d = 0; d < 4 && !contact; ++d) {
            const Move us = moves_[my_cell_][d], them = moves_[opp_cell_][d];
            contact = (us.first >= 0 && trail_[us.first] == opponent_) ||
                      (us.last >= 0 && trail_[us.last] == opponent_) ||
                      (them.first >= 0 && trail_[them.first] == seat_) ||
                      (them.last >= 0 && trail_[them.last] == seat_);
        }
        if (!contact) return planned;
        const DuelBoard start = current_board_();
        const bool two_turns = remaining_ > 1 && elapsed_ms_() < 0.85 * budget_ms_;
        double highest = -1e10;
        int choice = planned;
        for (int d = 0; d < 4; ++d) {
            const Move step = moves_[my_cell_][d];
            if (d == (my_dir_ ^ 1) || step.last < 0) continue;
            double value = 0;
            for (int reply = 0; reply < 4; ++reply) {
                if (probability_[reply] <= 0) continue;
                DuelBoard next = start;
                const auto down = duel_(next, d, reply, two_turns);
                double outcome = outcome_value_(down);
                if (two_turns && !down[0] && !down[1])
                    outcome = 0.78 * next_duel_value_(next);
                value += probability_[reply] * outcome;
            }
            // 切中概率需足以补偿中断圈地的损失。遇到会被切的路线，可改走当拍更安全的方向。
            if (d == planned) value += 0.30;
            if (owner_[step.last] == seat_) value += 0.04;
            if (value > highest) { highest = value; choice = d; }
        }
        return choice;
    }

    std::array<bool, CELLS> pending_{};
    int enemy_closure_ = UNREACHABLE;

    // 沿对手一条最短回家路线标出可能封闭的区域。缺陷格与裁判一致，允许外侧泛洪通过。
    void update_pending_() {
        pending_.fill(false);
        enemy_closure_ = UNREACHABLE;
        if (!opp_alive_ || opp_trail_len_ < 2) return;
        std::array<int, CELLS> parent, direction, depth;
        parent.fill(-1);
        parent[opp_cell_] = opp_cell_;
        depth[opp_cell_] = 0;
        int queue[CELLS], head = 0, tail = 0, end = -1;
        queue[tail++] = opp_cell_;
        // BFS 先碰到哪块敌方领地，就用那条返程做估计。加速第一小步碰到领地也会触发封口。
        while (head < tail && end < 0) {
            const int from = queue[head++];
            for (int d = 0; d < 4; ++d) {
                if (from == opp_cell_ && d == (opp_dir_ ^ 1)) continue;
                const Move step = moves_[from][d];
                if (step.first < 0 || trail_[step.first] == opponent_) continue;
                const bool first_home = owner_[step.first] == opponent_;
                const int k = first_home ? step.first : step.last;
                if (k < 0 || parent[k] >= 0 || trail_[k] == opponent_) continue;
                parent[k] = from;
                direction[k] = d;
                depth[k] = depth[from] + 1;
                if (owner_[k] == opponent_) { end = k; break; }
                queue[tail++] = k;
            }
        }
        if (end < 0) return;
        enemy_closure_ = depth[end];
        std::array<bool, CELLS> wall{};
        for (int k = 0; k < CELLS; ++k) wall[k] = owner_[k] == opponent_ || trail_[k] == opponent_;
        for (int k = end; k != opp_cell_; k = parent[k]) {
            wall[k] = wall[moves_[parent[k]][direction[k]].first] = true;
        }
        head = tail = 0;
        std::array<bool, CELLS> seen{};
        for (int k = 0; k < CELLS; ++k) {
            if (!wall[k] && (k < SIDE || k >= CELLS - SIDE || k % SIDE == 0 || k % SIDE == SIDE - 1)) {
                seen[k] = true;
                queue[tail++] = k;
            }
        }
        while (head < tail) {
            const int from = queue[head++];
            for (int d = 0; d < 4; ++d) {
                const int k = neighbor_(from, d);
                if (k >= 0 && !wall[k] && !seen[k]) {
                    seen[k] = true;
                    queue[tail++] = k;
                }
            }
        }
        for (int k = 0; k < CELLS; ++k)
            pending_[k] = !seen[k] && owner_[k] != opponent_ && protected_[k] < 0 && terrain_[k] != Wall;
    }

    // 估计对手当前最有利圈地路线的封口时间及范围。与最短返程的威胁估计分别处理。
    void project_reply_() {
        projected_turns_ = UNREACHABLE;
        projected_landing_ = -1;
        projected_swing_ = 0;
        exposed_value_ = 0;
        attack_line_.clear();
        if (!reply_planner_ || !opp_alive_) return;
        auto& other = *reply_planner_;
        const Plan& plan = other.saved_loop_;
        if (!plan.count || probability_[plan.legs[0].direction] < 0.35) return;
        Loop loop;
        if (!other.simulate_loop_(plan, loop)) return;
        int gain = 0, steal = 0;
        std::vector<int> capture;
        other.closure_gain_(loop.new_trail, gain, steal, capture);
        projected_claim_.fill(false);
        for (int k : capture) projected_claim_[k] = true;
        projected_turns_ = loop.turns;
        projected_landing_ = loop.landing;
        // gain 已含抢来的面值，steal 再计对手失去的那一份。这里衡量可能的分差摆动，尚未计周长。
        projected_swing_ = gain + steal;
        exposed_value_ = steal;
        attack_line_ = loop.new_trail;
    }

    // 对方封口时，抢走我方一个格会同时改变双方的面值。领先可能在一次封口后消失。
    // 在自家领地中寻找能更早接近敌带的落点，争取在对方画长之前就迫使其收线。
    int guard_move_(const Choice& local) {
        if (!reply_planner_ || !opp_alive_ || !existing_trail_.empty() || owner_[my_cell_] != seat_) return -1;
        const int lead = seat_ == 0 ? base_diff_ : -base_diff_;
        if (lead < 15) return -1;
        int invaded = 0;
        for (int k = 0; k < CELLS; ++k)
            if (trail_[k] == opponent_ && owner_[k] == seat_) invaded += terrain_[k] == Triple ? 3 : 1;
        const double threat = std::max(2.0 * exposed_value_, 3.0 * invaded + opp_trail_len_);
        // 同时与当前领先和当前圈地的收益率比较。只有丢地代价足够大，才值得放弃当前路线去守。
        if (threat < std::clamp(0.40 * lead, 18.0, 70.0) || threat < 8.0 * local.rate) return -1;
        // 先计算到现有轮廓及拟议攻击路线的距离，同时考虑加速区的第一小步。
        int dist[CELLS], queue[CELLS], head = 0, tail = 0;
        std::fill_n(dist, CELLS, UNREACHABLE);
        auto seed = [&](int k) {
            if (dist[k] == UNREACHABLE) { dist[k] = 0; queue[tail++] = k; }
        };
        for (int k = 0; k < CELLS; ++k) if (trail_[k] == opponent_) seed(k);
        for (int k : attack_line_) seed(k);
        if (!tail) return -1;
        // 从目标格反向搜索。加速中途切到轮廓也算命中。
        for (int k = 0; k < CELLS; ++k) {
            if (dist[k] != UNREACHABLE) continue;
            for (const Move& m : moves_[k]) {
                if (m.first >= 0 && dist[m.first] == 0 && m.last >= 0) {
                    dist[k] = 1; queue[tail++] = k; break;
                }
            }
        }
        while (head < tail) {
            int k = queue[head++];
            for (const auto& edge : preds_[k]) {
                if (dist[edge.from] != UNREACHABLE) continue;
                dist[edge.from] = 1 + dist[k];
                queue[tail++] = edge.from;
            }
        }
        int best = -1, nearest = dist[my_cell_];
        for (int d = 0; d < 4; ++d) {
            const Move m = moves_[my_cell_][d];
            if (d == (my_dir_ ^ 1) || hits_own_trail_(m) ||
                owner_[m.first] != seat_ || owner_[m.last] != seat_) continue;
            if (dist[m.last] < nearest) { nearest = dist[m.last]; best = d; }
        }
        return best;
    }

    double exposure_risk_(const Loop& loop) const {
        if (!has_races_) return 0.0;
        double risk = 0;
        for (int d = 0; d < 4; ++d) {
            if (probability_[d] <= 0) continue;
            int deadline = old_deadline_[d];
            for (int k : loop.new_trail) deadline = std::min(deadline, reply_touch_[d][k]);
            if (deadline <= loop.turns) risk += probability_[d];
        }
        return risk;
    }

    // 衡量本方封口之后还赶不赶得上切带。回家越慢或落点越偏远，
    // 对方越可能在本方下一次进攻前完成大圈。距离包含加速第一小步。
    int intercept_distance_[CELLS]{};
    int intercept_deadline_ = 0;
    double intercept_value_ = 0;

    void prepare_intercept_() {
        intercept_value_ = 0;
        if (!reply_planner_ || !opp_alive_ || opp_trail_len_ < 2) return;
        int fast_swing = 0, invasion = 0;
        for (int k = 0; k < CELLS; ++k) {
            const int face = terrain_[k] == Triple ? 3 : 1;
            if (pending_[k]) fast_swing += owner_[k] == seat_ ? 2 * face : face;
            if (owner_[k] == seat_ && trail_[k] == opponent_) invasion += face;
        }
        // 对手走大圈与沿最短路回家可能落在不同回合。选取威胁所对应的封口时间，作为赶去切带的期限。
        const bool projected = projected_turns_ <= remaining_ && projected_swing_ >= fast_swing;
        intercept_deadline_ = projected ? projected_turns_ : enemy_closure_;
        if (intercept_deadline_ > remaining_) return;
        intercept_value_ = std::max(0.7 * fast_swing, projected ? 0.55 * projected_swing_ : 0.0);
        // 短带最终收益不明，实际侵入己方领地的长度提供另一个保守估值。
        intercept_value_ = std::max(intercept_value_, 2.0 * invasion);
        if (intercept_value_ < 16) { intercept_value_ = 0; return; }
        int queue[CELLS], head = 0, tail = 0;
        std::fill_n(intercept_distance_, CELLS, UNREACHABLE);
        // 以所有下一拍能切带的出发格为种子；无需假定某个未来格必将经过。
        for (int k = 0; k < CELLS; ++k) {
            for (const Move& m : moves_[k]) {
                if (m.last >= 0 && (trail_[m.first] == opponent_ || trail_[m.last] == opponent_)) {
                    intercept_distance_[k] = 1;
                    queue[tail++] = k;
                    break;
                }
            }
        }
        while (head < tail) {
            const int cell = queue[head++];
            for (const auto& edge : preds_[cell]) {
                if (intercept_distance_[edge.from] != UNREACHABLE) continue;
                intercept_distance_[edge.from] = intercept_distance_[cell] + 1;
                queue[tail++] = edge.from;
            }
        }
    }

    double intercept_opportunity_(int turns, int cell) const {
        // 最短路没有计入转身和临时轮廓，临界点以数回合的余量平滑过渡。
        return std::clamp((intercept_deadline_ - turns - intercept_distance_[cell] + 3) / 7.0, 0.0, 1.0);
    }

    // 比较预计分差增量、落点及封口耗时。可能被对手先夺走的落点会使路线失效。
    int consider_loop_(const Plan& plan, Choice& best, double bias = 1.0) {
        static Loop loop;
        if (!simulate_loop_(plan, loop)) return UNREACHABLE;
        if (loop.turns > remaining_) return loop.turns;
        const int lead = seat_ == 0 ? base_diff_ : -base_diff_;
        // 最后几十拍若安全的小圈难以追回分差，保留少量存在切带窗口的大圈。
        // 只为足以扭转终局的路线开放，且不能指望熬过对手下一拍的直接切带。
        const bool at_risk = loop.deadline <= loop.turns;
        const bool chase = reply_planner_ && remaining_ <= 48 && lead < -remaining_ &&
                           loop.deadline >= 3 && loop.turns - loop.deadline <= 4;
        if (at_risk && !chase) return loop.turns;
        int gain_raw = 0, steal = 0;
        closure_gain_(loop.new_trail, gain_raw, steal, closure_got_);
        if (gain_raw <= 0) return loop.turns;
        const int diff = diff_after_fill_(closure_got_) - (seat_ == 0 ? base_diff_ : -base_diff_);
        // diff 是这次封口带来的分差增量。冒险路线至少要能把当前分差推到严格领先才值得继续算。
        if (at_risk && diff + lead <= 0) return loop.turns;
        double pending_loss = 0;
        // 对手先封口或同回合封口，可能夺走我们的返家落点，整条路线作废。
        if (loop.turns >= enemy_closure_ && pending_[loop.landing]) return loop.turns;
        // 我方先封口或同时封口，则在收益中扣掉重叠部分，避免为转眼就可能失去的格子绕远路。
        if (loop.turns <= enemy_closure_ && enemy_closure_ < UNREACHABLE) {
            for (int k : closure_got_) if (pending_[k]) pending_loss += score_of_cell_(k);
        }
        double counterplay = 0;
        if (projected_turns_ < UNREACHABLE) {
            if (loop.turns >= projected_turns_ && projected_claim_[loop.landing]) return loop.turns;
            bool breaks_return = false;
            for (int k : closure_got_) {
                if (k == projected_landing_) breaks_return = true;
                if (!projected_claim_[k]) continue;
                const double value = terrain_[k] == Triple ? 3.0 : 1.0;
                if (loop.turns > projected_turns_) counterplay += 0.6 * value;
                else if (loop.turns < projected_turns_ && !pending_[k]) counterplay -= 0.6 * value;
            }
            if (breaks_return && loop.turns < projected_turns_) counterplay += 0.45 * projected_swing_;
        }
        const double gain = diff + counterplay - pending_loss + std::max(0.0, settings_.enemy_weight - 2.0) * steal;
        if (gain <= 0) return loop.turns;
        // 比较敌方到当前位置、到封口落点各需几拍。正值代表落点更靠近对方，位置奖励还要受收益封顶。
        const int advance = enemy_touch_[my_cell_] - enemy_touch_[loop.landing];
        const double bonus = std::max(-0.30 * gain, std::min(0.60 * gain, active_.position_weight * advance));
        double risk = exposure_risk_(loop);
        // 到达时间描述对方“能切”，有翻盘机会时也比较对方未及时动手的分支。
        if (at_risk) risk = std::clamp(risk, 0.55, 0.88);
        // 预期损失包含已画轮廓作废与阵亡后的停机。未出门且尚有别的路线时尤其值得避开这种风险。
        double net = (1.0 - risk) * (gain + bonus) - risk * (6.0 + existing_trail_.size());
        if (intercept_value_ > 0) {
            const double before = intercept_opportunity_(0, my_cell_);
            const double after = intercept_opportunity_(loop.turns, loop.landing);
            // 例如现在能赶上、绕完圈就赶不上时，after - before 为负，要从进攻收益扣去错过的防守价值。
            net += intercept_value_ * (after - before);
        }
        if (chase && lead + diff > 0) net += (1.0 - risk) * std::min(240.0, -1.5 * lead);
        const double rate = bias * net / (loop.turns + active_.loop_overhead);
        const int first = plan.legs[0].direction;
        route_gain_[first] = std::max(route_gain_[first], gain);
        route_rate_[first] = std::max(route_rate_[first], rate);
        if (rate > best.rate) {
            best.rate = rate;
            best.direction = first;
            best.loop = plan;
            best.escape.clear();
        }
        return loop.turns;
    }

    bool hits_own_trail_(Move move) const {
        return move.last < 0 || trail_[move.first] == seat_ || trail_[move.last] == seat_;
    }
    int fallback_() {
        // 没找到可用计划时优先走最短返家方向。若所有方向都危险，逐轮放宽安全余量。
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
    struct SearchNode { int parent, direction, turns; bool outside; };
    // 有把握迫使对手收线时，也可以沿己方领地逼近。预测路线只用于估值，
    // 对手随时可能提早封口，因此这类拦截单独限制在有领地保护的路径上。
    int cut_horizon_() const {
        if (existing_trail_.empty() && exposed_value_ > 0 && projected_turns_ < UNREACHABLE)
            return std::max(enemy_home_turn_, std::min(projected_turns_, enemy_home_turn_ + 8));
        return enemy_home_turn_;
    }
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
    void consider_cut_(const SearchNode* tree, int from, int direction, int first_direction,
                       Choice& best, double stop_ms) {
        const int cut_turn = tree[from].turns + 1;
        if (cut_turn > cut_horizon_() || cut_turn > remaining_ || old_trail_deadline_ <= cut_turn) return;
        const Move strike = moves_[from][direction];
        const bool pressure = cut_turn > enemy_home_turn_ ||
            (cut_turn == enemy_home_turn_ && trail_[strike.first] != opponent_);
        if (pressure && (tree[from].outside || owner_[strike.first] != seat_ ||
                         owner_[strike.last] != seat_ || projected_turns_ < cut_turn ||
                         projected_turns_ == UNREACHABLE)) return;
        const double value = pressure
            ? exposed_value_ / (1.0 + 0.5 * (cut_turn - enemy_home_turn_))
            : 6.0 + 1.5 * opp_trail_len_ + 0.65 * exposed_value_;
        // 尚未算返程。即使把返程耗时当成零也胜不过当前方案时，可省掉后面的路径还原与搜索。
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
        const double rate = value / (cut_turn + 2.0 + 0.35 * static_cast<int>(escape.size()));
        if (rate > best.rate) {
            best.rate = rate;
            best.direction = first_direction;
            best.loop.count = 0;
            best.escape.clear();
            // 本拍就能切中才衔接这条返程。多拍后才能切中的目标，下拍仍可能因敌方提前封口而消失。
            if (cut_turn == 1) best.escape = escape;
        }
    }
    void search_cuts_(Choice& best, double stop_ms) {
        // 从每个合法首步分别寻找切点。候选还要通过 consider_cut_ 的到达时间和切后返家检查。
        if (opp_trail_len_ == 0) return;
        const int start = my_cell_, horizon = cut_horizon_();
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
                    if (turns > horizon || turns > remaining_) continue;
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
    void search_loops_(Choice& best, double stop_ms) {
        // 枚举直行后侧转的 L 形，再尝试折回的 U 形。已经封口的前缀无需继续延长。
        bool closed_straight[4]{};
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

    // 当起点嵌在狭小领地内，走完 U 形的第三边可能还在领地外。
    // 枚举第四边折返的矩形，用真实落点对齐第三边，兼容沿途的加速格。
    void search_rectangles_(Choice& best, double stop_ms) {
        if (remaining_ < 4) return;
        for (int first = 0; first < 4; ++first) {
            if (first == (my_dir_ ^ 1)) continue;
            int tip = my_cell_;
            for (int a = 1; a <= SIDE / 2; ++a) {
                tip = moves_[tip][first].last;
                if (tip < 0 || trail_[tip] >= 0 || (owner_[tip] != seat_ && enemy_touch_[tip] <= a)) break;
                for (int side = first < 2 ? 2 : 0, end = side + 2; side < end; ++side) {
                    int corner = tip;
                    for (int b = 1; b <= SIDE / 2; ++b) {
                        if (elapsed_ms_() >= stop_ms) return;
                        corner = moves_[corner][side].last;
                        if (corner < 0 || trail_[corner] >= 0 || a + b + 2 > remaining_) break;
                        if (owner_[corner] != seat_ && enemy_touch_[corner] <= a + b) break;
                        int back = corner;
                        for (int c = 1; c <= SIDE; ++c) {
                            back = moves_[back][first ^ 1].last;
                            if (back < 0 || trail_[back] >= 0) break;
                            if (owner_[back] == seat_ && owner_[corner] != seat_) break;
                            const int offset = first < 2 ? back / SIDE - my_cell_ / SIDE
                                                         : back % SIDE - my_cell_ % SIDE;
                            const int ahead = offset * (DX_[first] + DY_[first]);
                            if (ahead < -2) break;
                            if (ahead > 2 || owner_[back] == seat_) continue;
                            Plan plan;
                            plan.count = 4;
                            plan.legs[0] = {first, a};
                            plan.legs[1] = {side, b};
                            plan.legs[2] = {first ^ 1, c};
                            plan.legs[3] = {side ^ 1, -1};
                            if (consider_loop_(plan, best) <= a + b + c) break;
                        }
                    }
                }
            }
        }
    }

    int random_below_(int limit) {
        auto& state = rng_state_;
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return static_cast<int>(state % static_cast<uint32_t>(limit));
    }

    // 沿领地内的安全路径换一个出发点。前往边界的每一拍也计入收益分母，
    // 到达后每个出门方向都用完整封口路线估值，避免追逐表面分值高的空地。
    void search_launches_(Choice& best, double stop_ms) {
        if (!reply_planner_ || !existing_trail_.empty() || remaining_ < 6) return;
        int queue[CELLS], parent[CELLS], heading[CELLS], depth[CELLS];
        std::fill_n(parent, CELLS, -1);
        int head = 0, tail = 0;
        queue[tail++] = my_cell_;
        parent[my_cell_] = my_cell_;
        heading[my_cell_] = my_dir_;
        depth[my_cell_] = 0;
        const int heights[] = {1, 3, 5, 8, 12};
        const int widths[] = {2, 5, 9, 14};
        while (head < tail) {
            if (elapsed_ms_() >= stop_ms) return;
            const int k = queue[head++];
            for (int d = 0; d < 4; ++d) {
                const Move step = moves_[k][d];
                if (d == (heading[k] ^ 1) || step.last < 0 ||
                    trail_[step.first] >= 0 || trail_[step.last] >= 0) continue;
                if (owner_[step.first] == seat_ && owner_[step.last] == seat_) {
                    if (depth[k] < 8 && parent[step.last] < 0) {
                        parent[step.last] = k;
                        heading[step.last] = d;
                        depth[step.last] = depth[k] + 1;
                        queue[tail++] = step.last;
                    }
                    continue;
                }
                if (depth[k] < 1 || enemy_touch_[step.last] <= depth[k] + 3) continue;
                int path[8], n = 0;
                for (int back = k; back != my_cell_; back = parent[back]) path[n++] = heading[back];
                Plan plan;
                while (n > 0) {
                    const int dir = path[--n];
                    if (plan.count && plan.legs[plan.count-1].direction == dir)
                        ++plan.legs[plan.count-1].turns;
                    else plan.legs[plan.count++] = {dir, 1};
                }
                const int prefix = plan.count;
                for (int a : heights) {
                    if (elapsed_ms_() >= stop_ms) return;
                    plan.legs[prefix] = {d, a};
                    for (int side = d < 2 ? 2 : 0, end = side + 2; side < end; ++side) {
                        plan.count = prefix + 2;
                        plan.legs[prefix+1] = {side, -1};
                        const int close = consider_loop_(plan, best);
                        plan.count = prefix + 3;
                        plan.legs[prefix+2] = {d ^ 1, -1};
                        for (int b : widths) {
                            if (depth[k] + a + b >= close) break;
                            plan.legs[prefix+1] = {side, b};
                            consider_loop_(plan, best);
                        }
                    }
                }
            }
        }
    }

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
    void search_detours_(Choice& best) {
        // 先试一段出门路线，再用 BFS 寻找绕开障碍与自身轮廓的返程。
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
    static constexpr int BEAM_WIDTH = 24, BEAM_DEPTH = 30, BEAM_POOL = 1 + 4 * BEAM_WIDTH * BEAM_DEPTH;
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
        // 逐层扩展方向指令，只保留排名靠前的部分路线。闭合后仍交给统一的圈地评分比较。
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
                    const int area = beam_area_[parent] +
                                     (from % SIDE - start % SIDE) * (step.last / SIDE - from / SIDE) -
                                     (from / SIDE - start / SIDE) * (step.last % SIDE - from % SIDE);
                    // 未封口时，以经过格子的价值和路径张开的面积挑选下一层分支。真正封口后统一算分。
                    const double rank = value + 1.10 * std::abs(area) - 0.15 * home_turns_[step.last] +
                                        0.02 * std::min(30, deadline - depth);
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
    // 把一条已验证的圈地路线的一段边向外或向内平移，再沿原计划继续。
    // 洪泛和威胁校验会按实际加速落点重算；改形后终点无须与原终点重合。
    void improve_outline_(Choice& best, double stop_ms) {
        if (!reply_planner_ || best.loop.count == 0) return;
        for (int round = 0; round < 3; ++round) {
            const double old_rate = best.rate;
            const Plan original = best.loop;
            Loop closed;
            if (!simulate_loop_(original, closed)) return;
            int remaining = closed.turns;
            for (int edge = 0; edge < original.count && remaining > 0; ++edge) {
                const Leg leg = original.legs[edge];
                const int length = leg.turns < 0 ? remaining : std::min(leg.turns, remaining);
                remaining -= length;
                if (length < 2) continue;
                for (int side = leg.direction < 2 ? 2 : 0, end = side + 2; side < end; ++side) {
                    for (int offset : {1, 2, 4, 7}) {
                        if (elapsed_ms_() >= stop_ms) return;
                        for (int variant = 0; variant < 4; ++variant) {
                            const int prefix = variant == 0 || variant == 1 ? 0 : length / 3;
                            const int suffix = variant == 0 || variant == 2 ? 0 : length / 3;
                            Plan revised;
                            bool invalid = false;
                            auto append = [&](int d, int n) {
                                if (n == 0 || invalid) return;
                                if (revised.count && revised.legs[revised.count-1].direction == d) {
                                    int& last = revised.legs[revised.count-1].turns;
                                    last = n < 0 ? -1 : last + n;
                                } else if (revised.count < 16) revised.legs[revised.count++] = {d,n};
                                else invalid = true;
                            };
                            for (int j = 0; j < edge; ++j) append(original.legs[j].direction, original.legs[j].turns);
                            // 保留原边的首尾，把中段改走“侧移、平行前进、侧移回来”。经过加速格时，接点可能改变。
                            append(leg.direction,prefix);
                            append(side,offset);
                            append(leg.direction,length - prefix - suffix);
                            append(side ^ 1,offset);
                            append(leg.direction,suffix);
                            for (int j = edge + 1; j < original.count; ++j) append(original.legs[j].direction,original.legs[j].turns);
                            if (!invalid) consider_loop_(revised,best);
                        }
                    }
                }
            }
            if (best.rate <= old_rate) break;
        }
    }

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

    // 为每个方位各建一张返家距离图。最近的己方格常在刚走过的轮廓后方；
    // 换一个边界段作终点，有机会沿障碍绕行并封住更大的连通区域。
    void search_return_targets_(Choice& best, double stop_ms) {
        if (!reply_planner_ || remaining_ < 3) return;
        for (int side = 0; side < 4; ++side) {
            int dist[CELLS], queue[CELLS], head = 0, tail = 0;
            std::fill_n(dist, CELLS, UNREACHABLE);
            for (int k = 0; k < CELLS; ++k) {
                const int forward = DX_[side] * (k % SIDE - my_cell_ % SIDE) +
                                    DY_[side] * (k / SIDE - my_cell_ / SIDE);
                // 例如 side 向右，就从比束斑至少靠右两列的己方格同时向外搜索，得到这一侧的返程距离表。
                if (forward >= 2 && owner_[k] == seat_ && trail_[k] < 0) {
                    dist[k] = 0;
                    queue[tail++] = k;
                }
            }
            if (!tail) continue;
            while (head < tail) {
                const int k = queue[head++];
                for (auto edge : preds_[k]) {
                    const int from = edge.from;
                    const Move step = moves_[from][edge.direction];
                    if (dist[from] != UNREACHABLE || owner_[from] == seat_ || trail_[from] >= 0 ||
                        trail_[step.first] >= 0 || (owner_[step.first] == seat_ && owner_[k] != seat_)) continue;
                    dist[from] = dist[k] + 1;
                    queue[tail++] = from;
                }
            }
            for (int d = 0; d < 4; ++d) {
                if (d == (my_dir_ ^ 1)) continue;
                for (int a : {1, 2, 4, 7, 10, 14}) {
                    for (int bend = d < 2 ? 2 : 0, end = bend + 2; bend < end; ++bend) {
                        for (int b : {0, 2, 5, 9}) {
                            if (b == 0 && bend % 2) continue;
                            if (elapsed_ms_() >= stop_ms) return;
                            Plan plan;
                            plan.legs[0] = {d,a};
                            plan.legs[1] = {bend,b};
                            plan.count = b ? 2 : 1;
                            unsigned stamp = ++simulation_id_;
                            int k = my_cell_, heading = my_dir_;
                            bool valid = true, outside = !existing_trail_.empty();
                            for (int n = 0; n < a + b && valid; ++n) {
                                heading = n < a ? d : bend;
                                const Move m = moves_[k][heading];
                                if (m.last < 0) { valid = false; break; }
                                for (int j = 0; j < (m.first == m.last ? 1 : 2); ++j) {
                                    const int next = j ? m.last : m.first;
                                    if (trail_[next] >= 0 || visited_stamp_[next] == stamp ||
                                        (outside && owner_[next] == seat_)) { valid = false; break; }
                                    if (owner_[next] != seat_) { visited_stamp_[next] = stamp; outside = true; }
                                }
                                k = m.last;
                            }
                            if (!valid || !outside || dist[k] > std::min(30,remaining_ - a - b)) continue;
                            // 出门前缀已定。每拍选距离减一的合法落点，有多个选择就取敌方较晚才能触及的那步。
                            while (dist[k] > 0) {
                                int choice = -1, slack = -1;
                                for (int e = 0; e < 4; ++e) {
                                    const Move m = moves_[k][e];
                                    if (e == (heading ^ 1) || m.last < 0 || dist[m.last] + 1 != dist[k] ||
                                        (owner_[m.first] == seat_ && owner_[m.last] != seat_) ||
                                        trail_[m.first] >= 0 || trail_[m.last] >= 0 ||
                                        visited_stamp_[m.first] == stamp || visited_stamp_[m.last] == stamp) continue;
                                    const int safety = std::min(enemy_touch_[m.first],enemy_touch_[m.last]);
                                    if (safety > slack) { choice = e; slack = safety; }
                                }
                                if (choice < 0) break;
                                if (plan.legs[plan.count-1].direction == choice) ++plan.legs[plan.count-1].turns;
                                else if (plan.count < 16) plan.legs[plan.count++] = {choice,1};
                                else break;
                                const Move m = moves_[k][choice];
                                visited_stamp_[m.first] = visited_stamp_[m.last] = stamp;
                                k = m.last;
                                heading = choice;
                            }
                            if (dist[k] == 0) consider_loop_(plan,best);
                        }
                    }
                }
            }
        }
    }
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
            const double score = 2 * outside_value - 0.65 * std::abs(enemy_touch_[k] - 7) - 0.45 * distance[k];
            if (score > best_score) {
                best_score = score;
                best_direction = k == start ? -1 : first_direction[k];
            }
        }
        return best_direction;
    }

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

    // 完成威胁评估后，比较切带、规则环路、绕墙返程和束搜索生成的路线。
    int choose_move_() {
        route_gain_.fill(0);
        route_rate_.fill(0);
        prepare_distances_();
        update_pending_();
        project_reply_();
        prepare_intercept_();
        refine_threat_();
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
        // 每回合用裁判给出的实际位置核对计划。落点、回合号或阵亡记录对不上就重新选路。
        const bool on_plan = expected_cell_ == my_cell_ && expected_turn_ == turn_number_ &&
                             saved_deaths_ == my_deaths_ && !existing_trail_.empty();
        if (on_plan && escape_still_safe_()) {
            const int d = saved_escape_.front();
            saved_escape_.erase(saved_escape_.begin());
            expected_cell_ = moves_[my_cell_][d].last;
            expected_turn_ = turn_number_ + 1;
            return d;
        }
        Choice best;
        if (on_plan && saved_loop_.count > 0) {
            if (saved_loop_.legs[0].turns > 0 && --saved_loop_.legs[0].turns == 0) {
                for (int j = 1; j < saved_loop_.count; ++j) saved_loop_.legs[j - 1] = saved_loop_.legs[j];
                --saved_loop_.count;
            }
            if (saved_loop_.count) consider_loop_(saved_loop_, best, settings_.sticky_bias);
        }
        // 这些比例是从回合计时起点算起的截止时刻。前面的搜索若提前完成，后面的搜索就有更多时间。
        search_cuts_(best, 0.25 * budget_ms_);
        search_loops_(best, 0.70 * budget_ms_);
        search_rectangles_(best, 0.78 * budget_ms_);
        search_launches_(best, 0.84 * budget_ms_);
        search_return_targets_(best, 0.87 * budget_ms_);
        const int frontier = (best.direction < 0 || best.loop.count) ? frontier_move_(best.rate) : -1;
        // 先记住边界走位这个备选。后续搜索一旦找到评分更高的完整路线，就优先执行新路线。
        const double previous_rate = best.rate;
        search_detours_(best);
        search_beam_(best);
        refine_loops_(best);
        improve_outline_(best, budget_ms_);
        int d = best.direction >= 0 ? best.direction : safe_direction;
        if (frontier >= 0 && best.rate == previous_rate && frontier != d) {
            d = frontier;
            best.loop.count = 0;
        }
        if (best.direction < 0 || best.loop.count || frontier >= 0) {
            const int guard = guard_move_(best);
            if (guard >= 0 && guard != d) {
                d = guard;
                best.loop.count = 0;
                best.escape.clear();
            }
        }
        // 跨回合只保存当前胜出的计划和预期状态。裁判收到的是单个方向，下拍用新的棋盘重新核对。
        saved_loop_ = best.loop;
        saved_escape_.swap(best.escape);
        expected_cell_ = moves_[my_cell_][d].last;
        expected_turn_ = turn_number_ + 1;
        saved_deaths_ = my_deaths_;
        return d;
    }

    Settings settings_;
    Settings active_;
    bot_sdk::InitState init_;
    int seat_ = 0, opponent_ = 1;
    int max_turns_ = 600;

    Tile terrain_[CELLS]{};
    // 领地归属、临时轮廓、永久校准区独立编码，-1 表示对应层为空。敌带可以横穿我方领地。
    int owner_[CELLS], trail_[CELLS], protected_[CELLS];
    int spawn_[2]{};

    int turn_number_ = 0, remaining_ = 600;
    int my_cell_ = -1, my_dir_ = 0, my_deaths_ = 0;
    int opp_cell_ = -1, opp_dir_ = 0, opp_trail_len_ = 0;
    bool opp_alive_ = true;
    int opp_restart_ = 0;
    int deaths_ = 0;
    bool dead_ = false;
    int restart_turn_ = -1;

    int respawn_self_touch_[CELLS];
    int enemy_touch_[CELLS], home_turns_[CELLS], respawn_touch_[CELLS];
    int enemy_home_turn_ = UNREACHABLE, old_trail_deadline_ = UNREACHABLE;
    int enemy_near_turn_ = UNREACHABLE;
    std::vector<int> existing_trail_;

    Move moves_[CELLS][4];
    struct Incoming { int from, direction; };
    std::vector<Incoming> preds_[CELLS];

    int f0_ = 0, e0_ = 0, f1_ = 0, e1_ = 0, base_diff_ = 0;

    unsigned visited_stamp_[CELLS]{};
    unsigned simulation_id_ = 0;

    Plan saved_loop_;
    std::vector<int> saved_escape_;
    int expected_cell_ = -1, expected_turn_ = -1, saved_deaths_ = -1;

    using Clock = std::chrono::steady_clock;
    Clock::time_point turn_start_{};
    double budget_ms_ = 0.0;

    int detour_id_ = 0;
    int detour_blocked_[CELLS]{}, detour_seen_[CELLS]{}, detour_parent_[CELLS]{}, detour_direction_[CELLS]{};
    int detour_length_[CELLS]{}, detour_queue_[CELLS]{}, detour_back_[CELLS]{};

    int beam_cell_[BEAM_POOL]{}, beam_direction_[BEAM_POOL]{}, beam_parent_[BEAM_POOL]{};
    int beam_deadline_[BEAM_POOL]{}, beam_area_[BEAM_POOL]{}, beam_outside_[BEAM_POOL]{};
    double beam_value_[BEAM_POOL]{};

    std::array<bool, CELLS> fill_seen_{};
    std::array<int, CELLS> fill_queue_{};

    std::vector<int> closure_got_;
};

}

// 将己方统一放在 0 号座位的视角进行搜索，使同分路线的枚举顺序也随座位一起旋转。
class Strategy {
public:
    explicit Strategy(const bot_sdk::InitState& init)
        : rotated_(init.seat == 1), planner_(rotated_ ? rotate_init_(init) : init) {}

    std::string act(const bot_sdk::TurnState& state) {
        if (!rotated_) return planner_.act(state);
        auto local = state;
        rotate_grid_(local.owner, true);
        rotate_grid_(local.contour, true);
        // 旋转坐标时也要交换双方标识，使内部 seat 0 的束斑、领地、分数始终属于同一方。
        std::swap(local.beams[0], local.beams[1]);
        for (auto& beam : local.beams) {
            beam.x = yyglm::SIDE - 1 - beam.x;
            beam.y = yyglm::SIDE - 1 - beam.y;
            beam.dir = turn_back_(beam.dir);
            beam.seat ^= 1;
        }
        std::swap(local.score[0], local.score[1]);
        std::swap(local.lead_turns[0], local.lead_turns[1]);
        std::swap(local.time_us[0], local.time_us[1]);
        return std::string(1, turn_back_(planner_.act(local)[0]));
    }

private:
    static char turn_back_(char d) {
        switch (d) {
            case 'L': return 'R';
            case 'R': return 'L';
            case 'U': return 'D';
            default: return 'U';
        }
    }

    static void rotate_grid_(std::vector<std::string>& grid, bool swap_owners) {
        std::reverse(grid.begin(), grid.end());
        for (auto& row : grid) {
            std::reverse(row.begin(), row.end());
            if (swap_owners) for (char& c : row) {
                if (c == '0') c = '1';
                else if (c == '1') c = '0';
            }
        }
    }

    static bot_sdk::InitState rotate_init_(const bot_sdk::InitState& init) {
        auto points = init.map.calib();
        auto zones = init.map.boost_zones();
        auto terrain = init.map.terrain();
        auto rotate = [](bot_sdk::Point& p) {
            p.x = yyglm::SIDE - 1 - p.x;
            p.y = yyglm::SIDE - 1 - p.y;
        };
        for (auto& p : points) rotate(p);
        std::swap(points[0], points[1]);
        for (auto& zone : zones) {
            rotate(zone.marker);
            for (auto& point : zone.cells) rotate(point);
        }
        rotate_grid_(terrain, false);
        return {0, init.max_turns, {yyglm::SIDE, init.map.stage(), init.map.id(),
                                    std::move(terrain), points, std::move(zones)}};
    }

    bool rotated_;
    yyglm::Strategy planner_;
};
