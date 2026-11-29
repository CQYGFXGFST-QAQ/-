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
        const double bonus = std::max(-0.30 * gain, std::min(0.60 * gain, settings_.position_weight * advance));
        const double rate = bias * (gain + bonus) / (loop.turns + settings_.loop_overhead);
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
        int best_direction = my_dir_, shortest = UNREACHABLE + 1, best_slack = -1;
        for (int d = 0; d < 4; ++d) {
            const Move step = moves_[my_cell_][d];
            if (d == (my_dir_ ^ 1) || hits_own_trail_(step)) continue;
            const int distance = home_turns_[step.last];
            const int slack = std::min(enemy_touch_[step.first], enemy_touch_[step.last]);
            if (distance < shortest || (distance == shortest && slack > best_slack)) {
                best_direction = d;
                shortest = distance;
                best_slack = slack;
            }
        }
        return best_direction;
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
                    if (cut_turn + respawn_touch_[k] <= finish) return false;
                    drawn[k] = true;
                }
            }
            cell = step.last;
        }
        return true;
    }
