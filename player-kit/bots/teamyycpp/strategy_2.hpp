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

    // 【运行时数据】每回合由 prepare_distances_ 刷新，搜索过程中只读。
    int enemy_touch_[CELLS], home_turns_[CELLS], respawn_touch_[CELLS];
    int enemy_home_turn_ = UNREACHABLE, old_trail_deadline_ = UNREACHABLE;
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
