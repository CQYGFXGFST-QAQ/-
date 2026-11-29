// 在己方领地里先走几步再出门也有成本。把换边和圈地合成一条路线统一评分，
// 这样只有新边界带来的收益足以补偿赶路时间，机器人方会主动换边。
void searchStaging(Choice& best) {
    if (!existingTrail.empty()) return;
    int maxTravel = 8;
    int start = player[me].cell;
    int parent[CELLS], direction[CELLS], distance[CELLS], queue[CELLS];
    int reversed[CELLS], begin = 0, end = 0;
    fill(parent, parent + CELLS, -1);
    queue[end++] = start;
    parent[start] = start;
    distance[start] = 0;
    direction[start] = player[me].direction;
    while (begin < end && elapsedMs() < 0.85 * budgetMs) {
        int k = queue[begin++];
        for (int d = 0; d < 4; ++d) {
            Move step = moves[k][d];
            if (d == (direction[k] ^ 1) || step.last < 0 ||
                trail[step.first] >= 0 || trail[step.last] >= 0) continue;
            if (owner[step.first] == me && owner[step.last] == me) {
                if (distance[k] < maxTravel && parent[step.last] < 0) {
                    parent[step.last] = k;
                    direction[step.last] = d;
                    distance[step.last] = distance[k] + 1;
                    queue[end++] = step.last;
                }
                continue;
            }
            if (k == start || enemyTouch[step.first] <= distance[k] + 3) continue;
            int n = 0;
            for (int at = k; at != start; at = parent[at]) reversed[n++] = direction[at];
            Plan plan;
            while (n > 0) {
                int go = reversed[--n];
                if (plan.count > 0 && plan.legs[plan.count - 1].direction == go)
                    ++plan.legs[plan.count - 1].turns;
                else {
                    plan.legs[plan.count] = {go, 1};
                    ++plan.count;
                }
            }
            int head = plan.count;
            if (head + 3 > 16) continue;
            for (int i = 0; i < 12; ++i) {
                int side = (d < 2 ? 2 : 0) + (i & 1);
                plan.legs[head] = {d, 1 + randomBelow(10)};
                plan.legs[head+1] = {side, 1 + randomBelow(12)};
                plan.legs[head+2] = {d ^ 1, -1};
                plan.count = head + 3;
                considerLoop(plan, best);
            }
        }
    }
}
