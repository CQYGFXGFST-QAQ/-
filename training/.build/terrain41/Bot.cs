using System;
using System.Linq;
using System.Collections.Generic;
using System.Diagnostics;
class Bot {
const int SIDE = 41, CELLS = SIDE * SIDE, TURNS = 600, UNREACHABLE = 1000000;

#if PAPERBOT_TRAINING_BASELINE
const bool ACTIVE_DUEL=false;
#else
const bool ACTIVE_DUEL=true;
#endif
int[] DX = {0, 0, -1, 1}, DY = {-1, 1, 0, 0};
const string DIRECTIONS="UDLR";  
                    
const ulong FULL_ROW = (1UL << SIDE) - 1;
const int Plain=0,Triple=1,Boost=2,Wall=3;
int[] terrain=new int[CELLS];                      
int[] owner=new int[CELLS],trail=new int[CELLS],protectedBy=new int[CELLS];  
int me, opponent;                        
int turnNumber, moveLimit, initLimit;     
int[] spawn=new int[2];                             

struct Player{public int cell;public int direction;public int trailLength;public int score;public int deaths;public Player(int a0,int a1,int a2,int a3,int a4){cell=a0;direction=a1;trailLength=a2;score=a3;deaths=a4;}}
Player[] player=new Player[2]; 

class Settings {
    public double timeFraction = 0.78;         
    public double enemyWeight = 2.5;          
    public double loopOverhead = 20.0;        
    public double positionWeight = 4.0;       
    public double frontierThreshold = 1.25;   
    public int cutTargets = 8;                
    public int randomTrials = 4000;           
} Settings settings=new Settings();
Stopwatch clock=new Stopwatch();
double budgetMs;
double elapsedMs() { return clock.Elapsed.TotalMilliseconds; }
struct Move{public int first;public int last;public Move(int a0,int a1){first=a0;last=a1;}}
Move[][] moves=Enumerable.Range(0,CELLS).Select(k=>new Move[4]).ToArray();
struct Incoming{public int from;public int direction;public Incoming(int a0,int a1){from=a0;direction=a1;}}
List<Incoming>[] predecessors=Enumerable.Range(0,CELLS).Select(k=>new List<Incoming>()).ToArray();   
int neighbor(int cell, int direction) {
    int x = cell % SIDE + DX[direction], y = cell / SIDE + DY[direction];
    return x >= 0 && x < SIDE && y >= 0 && y < SIDE ? y * SIDE + x : -1;
}
void buildMovement() {
    foreach(var list in predecessors) list.Clear();
    for (int cell = 0; cell < CELLS; ++cell) {
        for (int d = 0; d < 4; ++d) {
            int first = neighbor(cell, d);
            if (terrain[cell] == Wall || first < 0 || terrain[first] == Wall) first = -1;
            int last = first;
            if (first >= 0 && terrain[first] == Boost) last = neighbor(first, d);
            if (last >= 0 && terrain[last] == Wall) last = -1;
            moves[cell][d] = new Move(first,last);
            if (last >= 0) predecessors[last].Add(new Incoming(cell,d));
        }
    }
}

int[] enemyTouch=new int[CELLS];    
int[] homeTurns=new int[CELLS];     
int enemyHomeTurn;       
int oldTrailDeadline;    
List<int> existingTrail=new List<int>();
void computeThreat(int start, int initialDirection, int[] touch) {
    int[] arrival=new int[CELLS],queue=new int[CELLS]; int begin = 0,end = 0;
    Fill(arrival,UNREACHABLE);
    Fill(touch,UNREACHABLE);
    arrival[start] = touch[start] = 0;
    queue[end++] = start;
    while (begin < end) {
        int cell = queue[begin++], t = arrival[cell] + 1;
        for (int d = 0; d < 4; ++d) {
            if (cell == start && initialDirection >= 0 && d == (initialDirection ^ 1)) continue;
            Move step = moves[cell][d];
            if (step.first < 0) continue;
            touch[step.first] = Math.Min(touch[step.first], t);
            if (step.last < 0) continue;
            touch[step.last] = Math.Min(touch[step.last], t);
            if (arrival[step.last] == UNREACHABLE) {
                arrival[step.last] = t;
                queue[end++] = step.last;
            }
        }
    }
    
    if (initialDirection >= 0) {
        int[] unrestricted=new int[CELLS];
        computeThreat(start, -1, unrestricted);
        for (int k = 0; k < CELLS; ++k) touch[k] = Math.Min(touch[k], 2 + unrestricted[k]);
    }
}
int[] respawnTouch=new int[CELLS];                 
void prepareDistances() {
    computeThreat(player[opponent].cell, player[opponent].direction, enemyTouch);
    existingTrail.Clear();
    oldTrailDeadline = enemyHomeTurn = UNREACHABLE;
    int[] queue=new int[CELLS]; int begin = 0,end = 0;
    Fill(homeTurns,UNREACHABLE);
    for (int cell = 0; cell < CELLS; ++cell) {
        if (trail[cell] == me) {
            existingTrail.Add(cell);
            oldTrailDeadline = Math.Min(oldTrailDeadline, enemyTouch[cell]);
        }
        if (owner[cell] == opponent) enemyHomeTurn = Math.Min(enemyHomeTurn, enemyTouch[cell]);
        if (owner[cell] == me && terrain[cell] != Wall && trail[cell] != me) {
            homeTurns[cell] = 0;
            queue[end++] = cell;
        }
    }
    while (begin < end) {
        int cell = queue[begin++];
        foreach (Incoming edge in predecessors[cell]) {
            Move step = moves[edge.from][edge.direction];
            if (homeTurns[edge.from] != UNREACHABLE || trail[step.first] == me || trail[edge.from] == me) continue;
            homeTurns[edge.from] = homeTurns[cell] + 1;
            queue[end++] = edge.from;
        }
    }
}

ulong[] fixedWall=new ulong[SIDE],tripleMask=new ulong[SIDE],neutralMask=new ulong[SIDE],rivalMask=new ulong[SIDE]; 
double scoreOfCell(int cell) {
    if (terrain[cell] == Wall || owner[cell] == me || protectedBy[cell] == opponent) return 0;
    double points = terrain[cell] == Triple ? 3.0 : 1.0;
    return owner[cell] == opponent ? points * settings.enemyWeight : points;
}
void prepareRows() {
    for (int y = 0; y < SIDE; ++y) {
        ulong barrier = 0, triple = 0, neutral = 0, rival = 0;
        for (int x = 0; x < SIDE; ++x) {
            int k = y * SIDE + x;
            ulong bit = 1UL << x;
            if (terrain[k] == Wall || owner[k] == me || trail[k] == me) barrier |= bit;
            if (terrain[k] == Wall || protectedBy[k] == opponent) continue;
            if (terrain[k] == Triple) triple |= bit;
            if (owner[k] < 0) neutral |= bit;
            if (owner[k] == opponent) rival |= bit;
        }
        fixedWall[y] = barrier;
        tripleMask[y] = triple;
        neutralMask[y] = neutral;
        rivalMask[y] = rival;
    }
}

ulong spread(ulong seeds, ulong open) {
    ulong left = seeds, right = seeds, leftOpen = open, rightOpen = open;
    for (int shift = 1; shift < SIDE; shift *= 2) {
        left |= leftOpen & (left << shift);
        right |= rightOpen & (right >> shift);
        leftOpen &= leftOpen << shift;
        rightOpen &= rightOpen >> shift;
    }
    return left | right;
}
class Loop {
    
    
    public int turns=0,landing=-1,deadline=UNREACHABLE;
    public List<int> newTrail=new List<int>();               
};
double enclosedGain(Loop loop) {
    ulong[] wall=new ulong[SIDE],reachable=new ulong[SIDE]; 
    Array.Copy(fixedWall,wall,SIDE);
    double gain = 0;
    foreach (int k in existingTrail) gain += scoreOfCell(k);
    foreach (int k in loop.newTrail) {
        wall[k / SIDE] |= 1UL << (k % SIDE);
        gain += scoreOfCell(k);
    }
    ulong edges = 1UL | (1UL << (SIDE - 1));
    for (int y = 0; y < SIDE; ++y)
        reachable[y] = (FULL_ROW & ~wall[y]) & (y == 0 || y == SIDE - 1 ? FULL_ROW : edges);
    bool changed = true;
    while (changed) {
        if (elapsedMs() >= budgetMs) return -1;
        changed = false;
        for (int pass = 0; pass < 2; ++pass) {
            for (int i = 0; i < SIDE; ++i) {
                int y = pass == 0 ? i : SIDE - 1 - i;
                ulong open = FULL_ROW & ~wall[y];
                ulong vertical = (y!=0 ? reachable[y - 1] : 0) | (y + 1 < SIDE ? reachable[y + 1] : 0);
                ulong next = spread(reachable[y] | (open & vertical), open);
                changed |= next != reachable[y];
                reachable[y] = next;
            }
        }
    }
    for (int y = 0; y < SIDE; ++y) {
        ulong inside = FULL_ROW & ~wall[y] & ~reachable[y];
        ulong neutral = inside & neutralMask[y], rival = inside & rivalMask[y];
        
        gain += Pop(neutral) + 2 * Pop(neutral & tripleMask[y]);
        gain += settings.enemyWeight * (Pop(rival) + 2 * Pop(rival & tripleMask[y]));
    }
    return gain;
}



struct Leg{public int direction;public int turns;public Leg(int a0,int a1){direction=a0;turns=a1;}}
class Plan {
    public Leg[] legs=new Leg[5]; public Plan Duplicate(){var p=(Plan)MemberwiseClone();p.legs=(Leg[])legs.Clone();return p;}
    public int count=0;
};
class Choice {
    public double rate=0;                    
    public int direction=-1;
    public Plan loop=new Plan();
    public List<int> escape=new List<int>();                 
};

Loop sharedLoop=new Loop();uint[] visitedStamp=new uint[CELLS]; uint simulationId;
bool simulateLoop(Plan plan, Loop loop) {
    if (++simulationId == 0) { Array.Clear(visitedStamp,0,CELLS); ++simulationId; }
    int cell = player[me].cell, heading = player[me].direction;
    bool outside = (existingTrail.Count!=0);
    loop.turns = 0;
    loop.deadline = oldTrailDeadline;
    loop.newTrail.Clear();
    for (int j = 0; j < plan.count; ++j) {
        Leg leg = plan.legs[j];
        if (leg.direction == (heading ^ 1)) return false;
        int limit = leg.turns < 0 ? SIDE : leg.turns;
        for (int i = 0; i < limit; ++i) {
            Move move = moves[cell][leg.direction];
            if (move.last < 0) return false;
            ++loop.turns;
            int[] path = {move.first, move.last};
            int length = move.first == move.last ? 1 : 2;
            for (int part = 0; part < length; ++part) {
                int k = path[part];
                
                if (trail[k] >= 0 || visitedStamp[k] == simulationId) return false;
                if (owner[k] == me) {
                    if (outside) {
                        
                        if (owner[move.last] != me || trail[move.last] >= 0) return false;
                        loop.landing = move.last;
                        return true;
                    }
                } else {
                    outside = true;
                    visitedStamp[k] = simulationId;
                    loop.newTrail.Add(k);
                    loop.deadline = Math.Min(loop.deadline, enemyTouch[k]);
                }
            }
            cell = move.last;
        }
        heading = leg.direction;
    }
    return false;
}
int considerLoop(Plan plan, Choice best, double bias = 1.0) {
    Loop loop=sharedLoop;
    if (!simulateLoop(plan, loop)) return UNREACHABLE;
    if (loop.turns > TURNS - turnNumber || loop.deadline <= loop.turns) return loop.turns;
    double gain = enclosedGain(loop);
    if (gain <= 0) return loop.turns;
    int advance = enemyTouch[player[me].cell] - enemyTouch[loop.landing];
    double bonus = ACTIVE_DUEL ? Math.Max(-0.30 * gain, Math.Min(0.60 * gain, settings.positionWeight * advance)) : 0.0;
    double rate = bias * (gain + bonus) / (loop.turns + settings.loopOverhead);
    if (rate > best.rate) {
        best.rate = rate;
        best.direction = plan.legs[0].direction;
        best.loop = plan.Duplicate();
        best.escape.Clear();
    }
    return loop.turns;
}

bool hitsOwnTrail(Move move) {
    return move.last < 0 || trail[move.first] == me || trail[move.last] == me;
}

int fallback() {
    int bestDirection = player[me].direction, shortest = UNREACHABLE + 1, bestSlack = -1;
    for (int d = 0; d < 4; ++d) {
        Move step = moves[player[me].cell][d];
        if (d == (player[me].direction ^ 1) || hitsOwnTrail(step)) continue;
        int distance = homeTurns[step.last];
        int slack = Math.Min(enemyTouch[step.first], enemyTouch[step.last]);
        if (distance < shortest || (distance == shortest && slack > bestSlack)) {
            bestDirection = d; shortest = distance; bestSlack = slack;
        }
    }
    return bestDirection;
}



bool findEscape(int start, int heading, bool[] blocked, int cutTurn, int exposedUntil,
                List<int> route, double stopMs) {
    route.Clear();
    if (owner[start] == me) return true;
    int[] parent=new int[CELLS],parentDirection=new int[CELLS],queue=new int[CELLS]; 
    Fill(parent,-1);
    int begin = 0, end = 0, goal = -1;
    parent[start] = start;
    queue[end++] = start;
    while (begin < end && goal < 0) {
        if ((begin & 127) == 0 && elapsedMs() >= stopMs) return false;
        int cell = queue[begin++];
        for (int d = 0; d < 4; ++d) {
            Move step = moves[cell][d];
            if ((cell == start && d == (heading ^ 1)) || step.last < 0) continue;
            if (parent[step.last] >= 0 || blocked[step.first] || blocked[step.last]) continue;
            if (owner[step.first] == me && owner[step.last] != me) continue;
            parent[step.last] = cell;
            parentDirection[step.last] = d;
            if (owner[step.last] == me) { goal = step.last; break; }
            queue[end++] = step.last;
        }
    }
    if (goal < 0) return false;
    for (int k = goal; k != start; k = parent[k]) route.Add(parentDirection[k]);
    route.Reverse();
    int finish = cutTurn + (int)(route.Count);
    if (finish > TURNS - turnNumber || exposedUntil <= finish) return false;
    bool[] drawn=new bool[CELLS]; 
    int waypoint = start;
    foreach (int d in route) {
        Move step = moves[waypoint][d];
        int[] path = {step.first, step.last};
        for (int j = 0; j < (step.first == step.last ? 1 : 2); ++j) {
            int k = path[j];
            if (drawn[k]) return false;
            if (owner[k] != me) {
                if (cutTurn + respawnTouch[k] <= finish) return false;
                drawn[k] = true;
            }
        }
        waypoint = step.last;
    }
    return true;
}


struct SearchNode{public int parent;public int direction;public int turns;public bool outside;public SearchNode(int a0,int a1,int a2,bool a3){parent=a0;direction=a1;turns=a2;outside=a3;}}

void considerCut(SearchNode[] tree, int from, int direction, int firstDirection,
                 Choice best, double stopMs) {
    int cutTurn = tree[from].turns + 1;
    if (cutTurn > enemyHomeTurn || cutTurn > TURNS - turnNumber || oldTrailDeadline <= cutTurn) return;
    
    if (cutTurn == enemyHomeTurn && trail[moves[from][direction].first] != opponent) return;
    double value = 6.0 + 1.5 * player[opponent].trailLength;
    if (value / (cutTurn + 2.0) <= best.rate) return;
    List<int> path=new List<int>{direction};
    for (int k = from; k != player[me].cell; k = tree[k].parent) path.Add(tree[k].direction);
    path.Reverse();
    bool[] blocked=new bool[CELLS]; 
    int exposedUntil = UNREACHABLE;
    foreach (int k in existingTrail) {
        blocked[k] = true;
        exposedUntil = Math.Min(exposedUntil, cutTurn + respawnTouch[k]);
    }
    int cell = player[me].cell;
    bool outside = (existingTrail.Count!=0);
    for (int action = 0; action < path.Count; ++action) {
        int d = path[action];
        Move step = moves[cell][d];
        int[] parts = {step.first, step.last};
        for (int i = 0; i < (step.first == step.last ? 1 : 2); ++i) {
            int k = parts[i];
            if (blocked[k]) return;
            if (owner[k] == me) {
                
                if (outside && (action + 1 != path.Count || owner[step.last] != me)) return;
            } else {
                if (enemyTouch[k] <= cutTurn) return;
                outside = blocked[k] = true;
                exposedUntil = Math.Min(exposedUntil, cutTurn + respawnTouch[k]);
            }
        }
        cell = step.last;
    }
    List<int> escape=new List<int>();
    if (!findEscape(cell, direction, blocked, cutTurn, exposedUntil, escape, stopMs)) return;
    double rate = value / (cutTurn + 2.0 + 0.35 * escape.Count);
    if (rate > best.rate) {
        best.rate = rate;
        best.direction = firstDirection;
        best.loop.count = 0;
        best.escape.Clear();
        if (cutTurn == 1) best.escape = escape;
    }
}

void searchCuts(Choice best, double stopMs) {
    if (player[opponent].trailLength == 0) return;
    int start = player[me].cell;
    
    for (int first = 0; first < 4 && elapsedMs() < stopMs; ++first) {
        if (first == (player[me].direction ^ 1)) continue;
        SearchNode[] tree=new SearchNode[CELLS]; 
        bool[] seen=new bool[CELLS]; 
        int[] queue=new int[CELLS]; int begin = 0,end = 0,examined = 0;
        tree[start] = new SearchNode(start, player[me].direction, 0, (existingTrail.Count!=0));
        seen[start] = true;
        queue[end++] = start;
        while (begin < end && examined < settings.cutTargets) {
            if ((begin & 31) == 0 && elapsedMs() >= stopMs) return;
            int cell = queue[begin++];
            for (int d = 0; d < 4; ++d) {
                if ((cell == start && d != first) || d == (tree[cell].direction ^ 1)) continue;
                Move step = moves[cell][d];
                if (hitsOwnTrail(step)) continue;
                int turns = tree[cell].turns + 1;
                if (turns > enemyHomeTurn || turns > TURNS - turnNumber) continue;
                if (trail[step.first] == opponent || trail[step.last] == opponent) {
                    considerCut(tree, cell, d, first, best, stopMs);
                    ++examined;
                    continue;
                }
                if (seen[step.last]) continue;
                bool left = tree[cell].outside || owner[step.first] != me;
                if ((tree[cell].outside && owner[step.first] == me) || (left && owner[step.last] == me)) continue;
                seen[step.last] = true;
                tree[step.last] = new SearchNode(cell, d, turns, left || owner[step.last] != me);
                queue[end++] = step.last;
            }
        }
    }
}

void searchLoops(Choice best, double stopMs) {
    int remaining = TURNS - turnNumber;
    bool[] closedStraight=new bool[4]; 
    
    for (int a = 1; a < SIDE && a <= remaining; ++a) {
        for (int first = 0; first < 4; ++first) {
            if (elapsedMs() >= stopMs) return;
            if (closedStraight[first] || first == (player[me].direction ^ 1)) continue;
            for (int side = first < 2 ? 2 : 0, end = side + 2; side < end; ++side) {
                Plan plan=new Plan();
                plan.legs[0] = new Leg(first, a); plan.legs[1] = new Leg(side, -1); plan.count = 2;
                int closedAt = considerLoop(plan, best);
                if (closedAt <= a) { closedStraight[first] = true; break; }
                plan.count = 3;
                plan.legs[2] = new Leg(first ^ 1, -1);
                int maxSide = Math.Min(SIDE - 1, Math.Min(remaining - a - 1, closedAt - a - 1));
                for (int b = 1; b <= maxSide; ++b) {
                    if ((b & 7) == 0 && elapsedMs() >= stopMs) return;
                    plan.legs[1].turns = b;
                    considerLoop(plan, best);
                }
            }
        }
    }
}
uint state=2463534242u; int randomBelow(int limit) {
    
    state ^= state << 13; state ^= state >> 17; state ^= state << 5;
    return (int)(state % (uint)limit);
}
void refineLoops(Choice best) {
    for (int i = 0; i < settings.randomTrials && elapsedMs() < budgetMs; ++i) {
        Plan plan=new Plan();
        if (best.loop.count>0 && randomBelow(2) == 0) {
            plan = best.loop.Duplicate();
            int index=randomBelow(plan.count); Leg leg=plan.legs[index];
            if (leg.turns < 0) continue;
            plan.legs[index].turns = Math.Max(1, Math.Min(SIDE - 1, leg.turns + randomBelow(9) - 4));
        } else {
            plan.count = 3 + randomBelow(3);
            int d = randomBelow(4);
            for (int j = 0; j < plan.count; ++j) {
                plan.legs[j] = new Leg(d, j + 1 == plan.count ? -1 : 1 + randomBelow(SIDE - 1));
                d = (d < 2 ? 2 : 0) + randomBelow(2);
            }
        }
        considerLoop(plan, best);
    }
}



int frontierMove(double loopRate) {
    if ((existingTrail.Count!=0) || loopRate >= settings.frontierThreshold || TURNS - turnNumber < 8) return -1;
    int start = player[me].cell;
    int[] distance=new int[CELLS],firstDirection=new int[CELLS],queue=new int[CELLS]; int begin = 0,end = 0;
    Fill(distance,UNREACHABLE);
    distance[start] = 0;
    queue[end++] = start;
    double bestScore = -1e12;
    int bestDirection = -1;
    while (begin < end) {
        if ((begin & 127) == 0 && elapsedMs() >= budgetMs) break;
        int k = queue[begin++];
        double outsideValue = 0;
        for (int d = 0; d < 4; ++d) {
            Move step = moves[k][d];
            if (step.last < 0 || trail[step.first] >= 0 || trail[step.last] >= 0) continue;
            if (k == start && (d == (player[me].direction ^ 1) ||
                Math.Min(enemyTouch[step.first], enemyTouch[step.last]) <= 1)) continue;
            if (owner[step.first] != me || owner[step.last] != me) {
                outsideValue = Math.Max(outsideValue, Math.Max(scoreOfCell(step.first), scoreOfCell(step.last)));
            } else if (distance[step.last] == UNREACHABLE) {
                distance[step.last] = distance[k] + 1;
                firstDirection[step.last] = k == start ? d : firstDirection[k];
                queue[end++] = step.last;
            }
        }
        if (outsideValue <= 0 || distance[k] + 4 >= TURNS - turnNumber) continue;
        double score = 2 * outsideValue - 0.65 * Math.Abs(enemyTouch[k] - 7) - 0.45 * distance[k];
        if (score > bestScore) {
            bestScore = score;
            bestDirection = k == start ? -1 : firstDirection[k];
        }
    }
    return bestDirection;
}

Plan savedLoop=new Plan();
List<int> savedEscape=new List<int>();
int expectedCell = -1, expectedTurn = -1, savedDeaths = -1;

bool escapeStillSafe() {
    int k = player[me].cell, deadline = oldTrailDeadline, heading = player[me].direction;
    for (int i = 0; i < (int)(savedEscape.Count) && turnNumber + i < TURNS; ++i) {
        int d = savedEscape[i];
        Move step = moves[k][d];
        if (d == (heading ^ 1) || step.last < 0 || trail[step.first] >= 0 || trail[step.last] >= 0) return false;
        if (owner[step.first] != me) deadline = Math.Min(deadline, enemyTouch[step.first]);
        if (owner[step.last] == me) return deadline > i + 1;
        if (owner[step.first] == me) return false;
        deadline = Math.Min(deadline, enemyTouch[step.last]);
        k = step.last; heading = d;
    }
    return false;
}
int chooseMove() {
    prepareDistances();
    prepareRows();
    int safeDirection = fallback();
    bool onPlan = expectedCell == player[me].cell && expectedTurn == turnNumber &&
                  savedDeaths == player[me].deaths && (existingTrail.Count!=0);
    if (onPlan && escapeStillSafe()) {
        int escapeDirection = savedEscape[0];
        savedEscape.RemoveAt(0);
        expectedCell = moves[player[me].cell][escapeDirection].last;
        expectedTurn = turnNumber + 1;
        return escapeDirection;
    }
    Choice best=new Choice();
    if (onPlan && savedLoop.count > 0) {
        if (savedLoop.legs[0].turns > 0 && --savedLoop.legs[0].turns == 0) {
            for (int j = 1; j < savedLoop.count; ++j) savedLoop.legs[j - 1] = savedLoop.legs[j];
            --savedLoop.count;
        }
        if (savedLoop.count>0) considerLoop(savedLoop, best, 1.02);
    }
    if (ACTIVE_DUEL) searchCuts(best, 0.25 * budgetMs);
    searchLoops(best, 0.70 * budgetMs);
    
    int frontier = ACTIVE_DUEL && (best.direction < 0 || best.loop.count>0) ? frontierMove(best.rate) : -1;
    double previousRate = best.rate;
    refineLoops(best);
    int d = best.direction >= 0 ? best.direction : safeDirection;
    if (frontier >= 0 && best.rate == previousRate && frontier != d) {
        d = frontier;
        best.loop.count = 0;
    }
    savedLoop = best.loop;
    savedEscape=best.escape;
    expectedCell = moves[player[me].cell][d].last;
    expectedTurn = turnNumber + 1;
    savedDeaths = player[me].deaths;
    return d;
}
static void Fill(int[] a,int v){for(int j=0;j<a.Length;j++)a[j]=v;}
static int Pop(ulong v){v-=((v>>1)&0x5555555555555555UL);v=(v&0x3333333333333333UL)+((v>>2)&0x3333333333333333UL);return (int)((((v+(v>>4))&0x0F0F0F0F0F0F0F0FUL)*0x0101010101010101UL)>>56);}
void ReadLayer(int[] a){Console.ReadLine();for(int y=0;y<SIDE;y++){string row=Console.ReadLine();for(int x=0;x<SIDE;x++)a[y*SIDE+x]=row[x]=='.'?-1:row[x]-'0';}}
void Run(){
 if(Console.ReadLine()!="INIT")return;var info=Console.ReadLine().Split(' ');
 if(info[0]!="41"||info[1]!="41"||info[2]!="600"||info[3]!="2")return;
 me=int.Parse(info[4]);opponent=1-me;moveLimit=int.Parse(info[5]);initLimit=int.Parse(info[6]);Fill(protectedBy,-1);
 for(int i=0;i<2;i++){var r=Console.ReadLine().Split(' ');int id=int.Parse(r[1]),x=int.Parse(r[2]),y=int.Parse(r[3]);spawn[id]=y*SIDE+x;
 for(int yy=Math.Max(0,y-1);yy<=Math.Min(SIDE-1,y+1);yy++)for(int xx=Math.Max(0,x-1);xx<=Math.Min(SIDE-1,x+1);xx++)protectedBy[yy*SIDE+xx]=id;}
 buildMovement();string line;
 while((line=Console.ReadLine())!=null){
 if(line=="TERRAIN"){for(int y=0;y<SIDE;y++){string row=Console.ReadLine();for(int x=0;x<SIDE;x++)terrain[y*SIDE+x]=".3+#".IndexOf(row[x]);}buildMovement();continue;}
 clock.Restart();turnNumber=int.Parse(line.Split(' ')[1]);
 for(int i=0;i<2;i++){var r=Console.ReadLine().Split(' ');player[int.Parse(r[1])]=new Player(int.Parse(r[3])*SIDE+int.Parse(r[2]),DIRECTIONS.IndexOf(r[4]),int.Parse(r[5]),int.Parse(r[6]),int.Parse(r[7]));}
 ReadLayer(owner);ReadLayer(trail);Console.ReadLine();if(turnNumber==0)computeThreat(spawn[opponent],-1,respawnTouch);
 budgetMs=settings.timeFraction*Math.Min(50,turnNumber==0?Math.Min(moveLimit,initLimit):moveLimit);
 int d=chooseMove();Console.WriteLine(turnNumber+" "+DIRECTIONS[d]);}
}
public static void Main(){new Bot().Run();}
}

