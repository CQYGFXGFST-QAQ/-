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
                double rank = value + 0.60 * abs(area) - 0.9 * homeTurns[step.last] + 0.02 * min(30, deadline - depth);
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
