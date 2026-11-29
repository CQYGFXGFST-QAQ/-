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
