// 对手离家时不能穿过自己已经画下的纸带。到达己方领地后这条限制才消失。
// 搜索状态同时记录朝向与是否已经封口，每条边是一整回合，触及时间包含加速中间格。
constexpr int THREAT_STATES = CELLS * 8;
int threatQueue[THREAT_STATES], threatDistance[THREAT_STATES];
void directionalThreat() {
    int start = player[opponent].cell, facing = player[opponent].direction;
    int closed = player[opponent].trailLength == 0 ? 1 : 0;
    int initial = (start * 2 + closed) * 4 + facing;
    fill(threatDistance, threatDistance + THREAT_STATES, -1);
    fill(enemyTouch, enemyTouch + CELLS, UNREACHABLE);
    int begin = 0, end = 0, deathTurn = UNREACHABLE;
    threatQueue[end++] = initial;
    threatDistance[initial] = 0;
    enemyTouch[start] = 0;
    while (begin < end) {
        int state = threatQueue[begin++];
        int from = state / 8, heading = state % 4;
        int arrival = threatDistance[state] + 1;
        for (int d = 0; d < 4; ++d) {
            if (d == (heading ^ 1)) continue;
            Move step = moves[from][d];
            int home = (state / 4) & 1;
            if (step.first < 0 || (home == 0 && trail[step.first] == opponent)) {
                deathTurn = min(deathTurn, arrival);
                continue;
            }
            enemyTouch[step.first] = min(enemyTouch[step.first], arrival);
            if (owner[step.first] == opponent) home = 1;
            if (step.last < 0 || (home == 0 && trail[step.last] == opponent)) {
                deathTurn = min(deathTurn, arrival);
                continue;
            }
            enemyTouch[step.last] = min(enemyTouch[step.last], arrival);
            if (owner[step.last] == opponent) home = 1;
            int next = (step.last * 2 + home) * 4 + d;
            if (threatDistance[next] >= 0) continue;
            threatDistance[next] = arrival;
            threatQueue[end++] = next;
        }
    }
    // 撞墙或断掉自己的旧带会立即回出生点，这也可能缩短进攻的距离。
    for (int k = 0; k < CELLS; ++k) enemyTouch[k] = min(enemyTouch[k], deathTurn + respawnTouch[k]);
}
