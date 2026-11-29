// 先试探一至两条直边，再用广度优先搜索绕墙回家。每个格记录父节点，
// 找到领地后倒推回程，把连续同向的多步压成一段，交给统一的封口模拟与评分。
int detourId, detourBlocked[CELLS], detourSeen[CELLS], detourParent[CELLS], detourDirection[CELLS];
int detourLength[CELLS], detourQueue[CELLS], detourBack[CELLS];
void tryDetour(Plan& plan, Choice& best, int rotation) {
    ++detourId;
    int cell = player[me].cell, heading = player[me].direction;
    int spent = 0, deadline = min(TURNS - turnNumber + 1, oldTrailDeadline);
    bool outside = !existingTrail.empty();
    for (int j = 0; j < plan.count; ++j) {
        Leg leg = plan.legs[j];
        if (leg.direction == (heading ^ 1)) return;
        for (int i = 0; i < leg.turns; ++i) {
            Move step = moves[cell][leg.direction];
            if (step.last < 0) return;
            ++spent;
            for (int part = 0; part < (step.first == step.last ? 1 : 2); ++part) {
                int k = part == 0 ? step.first : step.last;
                if (trail[k] >= 0 || detourBlocked[k] == detourId) return;
                if (owner[k] == me) {
                    if (outside) return;
                } else {
                    outside = true;
                    detourBlocked[k] = detourId;
                    deadline = min(deadline, enemyTouch[k]);
                }
            }
            cell = step.last;
        }
        heading = leg.direction;
    }
    if (!outside || spent + homeTurns[cell] >= deadline) return;
    int begin = 0, end = 0, goal = -1;
    detourSeen[cell] = detourId;
    detourLength[cell] = spent;
    detourDirection[cell] = heading;
    detourQueue[end++] = cell;
    while (begin < end && goal < 0) {
        int current = detourQueue[begin++];
        int arrival = detourLength[current] + 1;
        for (int j = 0; j < 4; ++j) {
            int d = (j + rotation) & 3;
            Move step = moves[current][d];
            if (d == (detourDirection[current] ^ 1) || step.last < 0) continue;
            if (detourSeen[step.last] == detourId || detourBlocked[step.first] == detourId ||
                detourBlocked[step.last] == detourId || trail[step.first] >= 0 || trail[step.last] >= 0) continue;
            if (arrival + homeTurns[step.last] >= deadline ||
                (owner[step.first] == me && owner[step.last] != me)) continue;
            detourSeen[step.last] = detourId;
            detourParent[step.last] = current;
            detourDirection[step.last] = d;
            detourLength[step.last] = arrival;
            if (owner[step.last] == me) { goal = step.last; break; }
            detourQueue[end++] = step.last;
        }
    }
    if (goal < 0) return;
    int length = 0;
    for (int k = goal; k != cell; k = detourParent[k]) detourBack[length++] = detourDirection[k];
    while (length > 0) {
        int d = detourBack[--length];
        if (plan.count > 0 && plan.legs[plan.count - 1].direction == d) {
            ++plan.legs[plan.count - 1].turns;
        } else {
            if (plan.count == 16) return;
            plan.legs[plan.count] = {d, 1};
            ++plan.count;
        }
    }
    if (plan.count > 0) considerLoop(plan, best);
}
void searchDetours(Choice& best) {
    int trials = 64;
    for (int i = 0; i < trials && elapsedMs() < 0.85 * budgetMs; ++i) {
        Plan plan;
        int first = i % 4;
        int side = (first < 2 ? 2 : 0) + randomBelow(2);
        plan.count = i == 0 ? 0 : (i % 3 == 0 ? 1 : 2);
        plan.legs[0] = {first, 1 + randomBelow(10)};
        plan.legs[1] = {side, 1 + randomBelow(12)};
        tryDetour(plan, best, randomBelow(4));
    }
}
