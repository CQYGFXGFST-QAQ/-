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
            exposed_until = std::min(exposed_until, cut_turn + respawn_touch_[k]);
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
                    exposed_until = std::min(exposed_until, cut_turn + respawn_touch_[k]);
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
