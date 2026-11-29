using System;
using System.Linq;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
class Bot {
const int MAXC=2304,SIDE=48,INF=1000000000;
int[] DX={0,0,-1,1},DY={-1,1,0,0};
const string DC="UDLR";
int W,H,MAX_TURNS,N,ME,turnNo;
int[] spx=new int[4],spy=new int[4],own=new int[MAXC],trl=new int[MAXC],prot=new int[MAXC],hd=new int[MAXC],deMin=new int[MAXC],Te=new int[4];
int[][] adj=Enumerable.Range(0,MAXC).Select(i=>new int[4]).ToArray(), deE=Enumerable.Range(0,4).Select(i=>new int[MAXC]).ToArray();
struct Player {public int x,y,dir,tl,area,deaths;}
Player[] pl=new Player[4]; int minDeEx,margin; double EW=2.5,overhead,budget=180;
class Cfg {public double positionWeight=4.0,frontierRate=1.25; public double cutBase=6.0,cutPerTrailCell=1.5;public int cutTargets=8,refinementTrials=96;}
Cfg cfg=new Cfg();
List<int> myTrail=new List<int>();
struct Leg {public int d,len;public Leg(int a,int b){d=a;len=b;}}
uint state=2463534242u;
int axisLimit(int d){return (d<2?H:W)-1;}
int head(int p){return pl[p].x+pl[p].y*W;}
bool inb(int x,int y){return x>=0&&x<W&&y>=0&&y<H;}
bool decSaved(){Leg l=savedLoop[0];l.len--;savedLoop[0]=l;return l.len==0;}
static void Fill(int[] a,int n,int v){for(int i=0;i<n;++i)a[i]=v;}
static int Pop(ulong v){v-=((v>>1)&0x5555555555555555UL);v=(v&0x3333333333333333UL)+((v>>2)&0x3333333333333333UL);return (int)((((v+(v>>4))&0x0F0F0F0F0F0F0F0FUL)*0x0101010101010101UL)>>56);}
Stopwatch watch=new Stopwatch();bool timed;double elapsedMs(){return timed?watch.Elapsed.TotalMilliseconds:0;}
Sim sharedSim=new Sim();ulong[] sharedWall=new ulong[48],sharedReach=new ulong[48];
AttackTree[] sharedTrees={new AttackTree(),new AttackTree(),new AttackTree(),new AttackTree()};

class Sim {
    public int L, nt;
    public int landing = -1;
    public int[] tcells=new int[5*SIDE+1];
};
uint[] stamp=new uint[MAXC]; uint generation;
bool simulate(Leg[] legs, int count, Sim s) {
    if (++generation == 0) { Array.Clear(stamp,0,MAXC); ++generation; }
    int k = head(ME), prev = pl[ME].dir;
    bool outside = pl[ME].tl > 0;
    s.L = s.nt = 0;
    for (int j = 0; j < count; ++j) {
        int d = legs[j].d;
        if (d == (prev ^ 1)) return false;
        int length = legs[j].len < 0 ? axisLimit(d) : legs[j].len;
        for (int i = 0; i < length; ++i) {
            k = adj[k][d];
            if (k < 0 || trl[k] >= 0 || stamp[k] == generation) return false;
            ++s.L;
            if (own[k] == ME) {
                if (outside) { s.landing = k; return true; }
            } else {
                outside = true;
                stamp[k] = generation;
                s.tcells[s.nt++] = k;
            }
        }
        prev = d;
    }
    return false;
}
bool pathSafe(Sim s) {
    int end = s.L + margin;
    if (minDeEx <= end) return false;
    for (int i = 0; i < s.nt; ++i)
        if (deMin[s.tcells[i]] <= end) return false;
    return true;
}

ulong[] rOwnMe=new ulong[48],rTrlMe=new ulong[48],rNeuNP=new ulong[48],rEneNP=new ulong[48]; ulong rFull;
double constGain;  // value of my existing trail cells
double cellVal(int k) {
    if (prot[k] != -1 && prot[k] != ME) return 0;
    if (own[k] == ME) return 0;
    return own[k] == -1 ? 1.0 : EW;
}
ulong hfill(ulong seed, ulong free) {
    ulong g = seed, p = free;
    g |= p & (g << 1); p &= p << 1;
    g |= p & (g << 2); p &= p << 2;
    g |= p & (g << 4); p &= p << 4;
    g |= p & (g << 8); p &= p << 8;
    g |= p & (g << 16); p &= p << 16;
    g |= p & (g << 32);
    return g;
}
ulong hfillR(ulong seed, ulong free) {
    ulong g = seed, p = free;
    g |= p & (g >> 1); p &= p >> 1;
    g |= p & (g >> 2); p &= p >> 2;
    g |= p & (g >> 4); p &= p >> 4;
    g |= p & (g >> 8); p &= p >> 8;
    g |= p & (g >> 16); p &= p >> 16;
    g |= p & (g >> 32);
    return g;
}
void buildRows() {
    rFull = (W == 64) ? ~0UL : ((1UL << W) - 1);
    for (int y = 0; y < H; y++) {
        ulong o = 0, t = 0, n = 0, e = 0;
        for (int x = 0; x < W; x++) {
            int k = y * W + x;
            if (own[k] == ME) o |= 1UL << x;
            if (trl[k] == ME) t |= 1UL << x;
            if (!(prot[k] != -1 && prot[k] != ME)) {
                if (own[k] == -1) n |= 1UL << x;
                else if (own[k] != ME) e |= 1UL << x;
            }
        }
        rOwnMe[y] = o; rTrlMe[y] = t; rNeuNP[y] = n; rEneNP[y] = e;
    }
    constGain = 0;
    foreach (int k in myTrail) constGain += cellVal(k);
}
// exact weighted gain of completing the sim'd loop (bit-parallel flood fill)
double exactGain(Sim s) {
    ulong[] wall=sharedWall,reach=sharedReach;
    for (int y = 0; y < H; y++) { wall[y] = rOwnMe[y] | rTrlMe[y]; reach[y] = 0; }
    double g = constGain;
    for (int i = 0; i < s.nt; i++) {
        int k = s.tcells[i];
        wall[k / W] |= 1UL << (k % W);
        g += cellVal(k);
    }
    ulong edge = 1UL | (1UL << (W - 1));
    for (int y = 0; y < H; y++) {
        ulong fr = ~wall[y] & rFull;
        reach[y] = (y == 0 || y == H - 1) ? fr : (fr & edge);
    }
    bool ch = true;
    while (ch) {
        if (elapsedMs() >= budget) return -1.0;
        ch = false;
        for (int y = 0; y < H; y++) {
            ulong fr = ~wall[y] & rFull;
            ulong sd = reach[y] | (fr & ((y > 0 ? reach[y - 1] : 0) | (y < H - 1 ? reach[y + 1] : 0)));
            ulong nr = hfill(sd, fr) | hfillR(sd, fr);
            if (nr != reach[y]) { reach[y] = nr; ch = true; }
        }
        for (int y = H - 1; y >= 0; y--) {
            ulong fr = ~wall[y] & rFull;
            ulong sd = reach[y] | (fr & ((y > 0 ? reach[y - 1] : 0) | (y < H - 1 ? reach[y + 1] : 0)));
            ulong nr = hfill(sd, fr) | hfillR(sd, fr);
            if (nr != reach[y]) { reach[y] = nr; ch = true; }
        }
    }
    for (int y = 0; y < H; y++) {
        ulong enc = ~wall[y] & rFull & ~reach[y];
        if (enc!=0) g += Pop(enc & rNeuNP[y]) + EW * Pop(enc & rEneNP[y]);
    }
    return g;
}

int manhattan(int a, int b) { return Math.Abs(a % W - b % W) + Math.Abs(a / W - b / W); }

void prepare() {
    int size = W * H;
    int[] queue=new int[MAXC]; int front=0,back=0;
    myTrail.Clear();
    for (int k = 0; k < size; ++k) {
        if (trl[k] == ME) myTrail.Add(k);
        hd[k] = INF;
        if (own[k] == ME && trl[k] != ME) { hd[k] = 0; queue[back++] = k; }
        deMin[k] = INF;
    }
    while (front < back) {
        int k = queue[front++];
        foreach (int next in adj[k]) {
            if (next < 0 || hd[next] != INF || trl[next] == ME) continue;
            hd[next] = hd[k] + 1;
            queue[back++] = next;
        }
    }
    for (int e = 0; e < N; ++e) {
        if (e == ME) continue;
        int start = head(e);
        // Ignore obstacles after the first move: an enemy trail may vanish on closure.
        int[] first=new int[4]; int count=0;
        for (int d = 0; d < 4; ++d) {
            int next = adj[start][d];
            if (d != (pl[e].dir ^ 1) && next >= 0 && trl[next] != e) first[count++] = next;
        }
        Te[e] = INF;
        for (int k = 0; k < size; ++k) {
            int t = k == start ? 0 : INF;
            for (int i = 0; i < count; ++i) t = Math.Min(t, 1 + manhattan(first[i], k));
            deE[e][k] = t;
            deMin[k] = Math.Min(deMin[k], t);
            if (own[k] == e) Te[e] = Math.Min(Te[e], t);
        }
    }
    buildRows();
    minDeEx = INF;
    foreach (int k in myTrail) minDeEx = Math.Min(minDeEx, deMin[k]);
}

int fallback() {
    int best = pl[ME].dir >= 0 ? pl[ME].dir : 0, bestHome = INF, bestRoom = -1, bestSlack = -1;
    bool found = false;
    for (int d = 0; d < 4; ++d) {
        int k = adj[head(ME)][d];
        if (d == (pl[ME].dir ^ 1) || k < 0 || trl[k] == ME) continue;
        int room = 0;
        foreach (int n in adj[k])
            if (n >= 0 && n != head(ME) && trl[n] != ME && own[n] == ME) ++room;
        if (!found || hd[k] < bestHome || (hd[k] == bestHome &&
            (deMin[k] > bestSlack || (deMin[k] == bestSlack && room > bestRoom)))) {
            best = d; bestHome = hd[k]; bestRoom = room; bestSlack = deMin[k]; found = true;
        }
    }
    return best;
}

class Choice {
    public double rate = 0;
    public int direction = -1;
    public List<Leg> loop=new List<Leg>();
    public List<int> escape=new List<int>();
};
List<Leg> savedLoop=new List<Leg>();
List<int> savedEscape=new List<int>();
int expected = -1, savedDeaths = -1, expectedTurn = -1;

// Compares legal loop candidates. Travelling inside territory before departure is allowed.
int considerLoop(Leg[] legs, int n, int remaining, Choice best, double bias = 1.0) {
    Sim s=sharedSim;
    if (!simulate(legs, n, s)) return INF;
    if (s.L > remaining || !pathSafe(s)) return s.L;
    double gain = exactGain(s);
    if (gain <= 0) return s.L;
    // A closure toward the opponent also puts pressure on their next excursion.
    double positionBonus = 0;
    if (N == 2) {
        int advance = deMin[head(ME)] - deMin[s.landing];
        positionBonus = Math.Max(-0.30 * gain, Math.Min(0.60 * gain, cfg.positionWeight * advance));
    }
    double rate = bias * (gain + positionBonus) / (s.L + overhead);
    if (rate <= best.rate) return s.L;
    best.rate = rate;
    best.direction = legs[0].d;
    best.loop.Clear(); for(int z=0;z<n;z++) best.loop.Add(legs[z]);
    best.escape.Clear();
    return s.L;
}

// Re-check the route after a cut against the actual board and all current opponents.
bool canFinishEscape(List<int> route, int remaining) {
    if ((route.Count==0) || pl[ME].tl == 0) return false;
    int k = head(ME), prev = pl[ME].dir, slack = minDeEx;
    for (int i = 0; i < (int)(route.Count) && i < remaining; ++i) {
        int d = route[i];
        k = adj[k][d];
        if (d == (prev ^ 1) || k < 0 || trl[k] >= 0) return false;
        if (own[k] == ME) return slack > i + 1 + margin;
        slack = Math.Min(slack, deMin[k]);
        prev = d;
    }
    return false;
}

struct Cut { public int cell, enemy, steps, first; public Cut(int k,int e,int s,int f){cell=k;enemy=e;steps=s;first=f;} }
class AttackTree {
    public int[] parentDir=new int[MAXC],depth=new int[MAXC];
};
void collectCuts(int first, int remaining, AttackTree tree, List<Cut> cuts, double until) {
    int start = head(ME), next = adj[start][first];
    if (first == (pl[ME].dir ^ 1) || next < 0 || trl[next] == ME) return;
    int[] counts=new int[4],queue=new int[MAXC]; int front=0,back=0;
    bool[] outside=new bool[MAXC];
    Fill(tree.depth,W*H,INF);
    tree.depth[start] = 0;
    tree.depth[next] = 1;
    tree.parentDir[next] = first;
    outside[next] = pl[ME].tl > 0 || own[next] != ME;
    queue[back++] = next;
    while (front < back) {
        if ((front & 127) == 0 && elapsedMs() >= until) return;
        int k = queue[front++], steps = tree.depth[k], e = trl[k];
        if (e >= 0 && e != ME) {
            // In duels a cut on the closing tick resolves before the victim captures.
            int latest = Te[e] - (N == 2 ? 0 : 1);
            if (pl[e].tl > 0 && steps <= latest && counts[e] < cfg.cutTargets) {
                cuts.Add(new Cut(k,e,steps,first));
                ++counts[e];
            }
            continue; // A different or earlier cut changes the board.
        }
        if (steps >= remaining || (outside[k] && own[k] == ME)) continue;
        for (int d = 0; d < 4; ++d) {
            int n = adj[k][d];
            if (n < 0 || trl[n] == ME || tree.depth[n] != INF) continue;
            tree.depth[n] = steps + 1;
            tree.parentDir[n] = d;
            outside[n] = outside[k] || own[n] != ME;
            queue[back++] = n;
        }
    }
}

// Shortest escape with the entire still-exposed trail blocked. A failed threat
// threshold can only increase the required return time, so retry with that bound.
bool findEscape(int cut, int incoming, bool[] blocked, int[] danger,
                int steps, int remaining, int exposure, List<int> route, double until) {
    if (own[cut] == ME) return steps <= remaining;
    int horizon = steps + 1;
    while (horizon <= remaining && exposure > horizon + margin && elapsedMs() < until) {
        int[] queue=new int[MAXC],parent=new int[MAXC]; int front=0,back=0;
        Fill(parent,W*H,-1);
        queue[back++] = cut; parent[cut] = incoming;
        int goal = -1;
        while (front < back && goal < 0) {
            if ((front & 127) == 0 && elapsedMs() >= until) return false;
            int k = queue[front++];
            for (int d = 0; d < 4; ++d) {
                int n = adj[k][d];
                if ((k == cut && d == (incoming ^ 1)) || n < 0 || blocked[n] || parent[n] >= 0) continue;
                if (own[n] != ME && danger[n] <= horizon + margin) continue;
                if (trl[n] >= 0 && trl[n] != ME && trl[n] != trl[cut]) continue;
                parent[n] = d;
                if (own[n] == ME) { goal = n; break; }
                queue[back++] = n;
            }
        }
        if (goal < 0) return false;
        route.Clear();
        int slack = exposure;
        for (int k = goal; k != cut; k = adj[k][parent[k] ^ 1]) {
            route.Add(parent[k]);
            if (own[k] != ME) slack = Math.Min(slack, danger[k]);
        }
        int finish = steps + (int)(route.Count);
        if (finish <= remaining && slack > finish + margin) {
            route.Reverse();
            return true;
        }
        if (finish <= horizon || finish > remaining) return false;
        horizon = finish;
    }
    return false;
}

void considerCut(Cut c, AttackTree tree, int remaining, Choice best, double until) {
    double value = cfg.cutBase + cfg.cutPerTrailCell * pl[c.enemy].tl;
    if (value / (c.steps + 2.0) <= best.rate || minDeEx <= c.steps + margin) return;
    bool[] blocked=new bool[MAXC];
    int[] danger=new int[MAXC];
    int spawn = spy[c.enemy] * W + spx[c.enemy];
    for (int k = 0; k < W * H; ++k) {
        danger[k] = c.steps + manhattan(spawn, k);
        for (int o = 0; o < N; ++o)
            if (o != ME && o != c.enemy) danger[k] = Math.Min(danger[k], deE[o][k]);
    }
    int exposure = INF;
    foreach (int k in myTrail) {
        blocked[k] = true;
        exposure = Math.Min(exposure, danger[k]);
    }
    for (int k = c.cell; k != head(ME); k = adj[k][tree.parentDir[k] ^ 1]) {
        if (own[k] == ME) continue;
        if (deMin[k] <= c.steps + margin) return;
        blocked[k] = true;
        exposure = Math.Min(exposure, danger[k]);
    }
    List<int> escape=new List<int>();
    if (!findEscape(c.cell, tree.parentDir[c.cell], blocked, danger, c.steps, remaining, exposure, escape, until)) return;
    double rate = value / (c.steps + 2.0 + 0.35 * escape.Count);
    if (rate <= best.rate) return;
    best.rate = rate;
    best.direction = c.first;
    best.loop.Clear();
    best.escape.Clear();
    if (c.steps == 1) best.escape = escape;
}

void searchAttacks(int remaining, Choice best, double until) {
    bool target = false;
    for (int e = 0; e < N; ++e)
        if (e != ME && pl[e].tl > 0) target = true;
    if (!target || remaining <= 0 || cfg.cutTargets <= 0) return;
    AttackTree[] trees=sharedTrees;
    List<Cut> cuts=new List<Cut>();
    for (int d = 0; d < 4 && elapsedMs() < until; ++d)
        collectCuts(d, remaining, trees[d], cuts, until);
    cuts=cuts.OrderBy(c=>c.steps).ToList();
    foreach (Cut c in cuts) {
        if (elapsedMs() >= until) break;
        considerCut(c, trees[c.first], remaining, best, until);
    }
}


void searchLoops(int remaining, Choice best, double until) {
    // Interleave directions at each length so one long edge cannot monopolize the budget.
    bool[] closedOnFirst=new bool[4];
    int span = Math.Max(axisLimit(0), axisLimit(2));
    for (int a = 1; a <= span && a <= remaining; ++a) {
        for (int first = 0; first < 4; ++first) {
            if (elapsedMs() >= until) return;
            if (closedOnFirst[first] || first == (pl[ME].dir ^ 1) || a > axisLimit(first)) continue;
            int x = pl[ME].x + a * DX[first], y = pl[ME].y + a * DY[first];
            if (!inb(x, y)) continue;
            for (int side = first < 2 ? 2 : 0, stop = side + 2; side < stop; ++side) {
                Leg[] legs={new Leg(first,a),new Leg(side,-1),new Leg(first^1,-1)};
                int closedAt = considerLoop(legs, 2, remaining, best);
                if (closedAt <= a) { closedOnFirst[first] = true; break; }
                // Longer second legs would close at the identical cell.
                int run = Math.Min(Math.Min(axisLimit(side), remaining - a - 1), closedAt - a - 1);
                for (int b = 1; b <= run; ++b) {
                    if (!inb(x + b * DX[side], y + b * DY[side])) break;
                    if ((b & 7) == 0 && elapsedMs() >= until) return;
                    legs[1].len = b;
                    considerLoop(legs, 3, remaining, best);
                }
            }
        }
    }
}

int randomBelow(int limit) {
    
    state ^= state << 13; state ^= state >> 17; state ^= state << 5;
    return (int)(state % (uint)limit);
}
void refineLoops(int remaining, Choice best) {
    for (int i = 0; i < cfg.refinementTrials && elapsedMs() < budget; ++i) {
        Leg[] legs=new Leg[5];
        int n;
        if ((best.loop.Count!=0) && randomBelow(2) == 0) {
            n = (int)(best.loop.Count);
            best.loop.CopyTo(legs);
            int j = (int)(randomBelow(n));
            if (legs[j].len < 0) continue;
            int span = axisLimit(legs[j].d);
            if (span < 1) continue;
            int change = (int)(randomBelow(9)) - 4;
            if (change==0) continue;
            legs[j].len = Math.Max(1, Math.Min(span, legs[j].len + change));
        } else {
            n = 3 + (int)(randomBelow(3));
            int d = (int)(randomBelow(4));
            if (d == (pl[ME].dir ^ 1)) continue;
            for (int j = 0; j < n; ++j) {
                int span = Math.Max(1, Math.Min(axisLimit(d), remaining));
                legs[j]=new Leg(d,j==n-1?-1:1+randomBelow(span));
                d = (d < 2 ? 2 : 0) + (int)(randomBelow(2));
            }
        }
        considerLoop(legs, n, remaining, best);
    }
}

// Reposition through owned territory when there is little to gain at this boundary.
int frontierMove(int remaining, double loopRate) {
    if (pl[ME].tl != 0 || remaining < 8 || loopRate >= cfg.frontierRate) return -1;
    int start = head(ME);
    int[] distance=new int[MAXC],first=new int[MAXC],queue=new int[MAXC];
    Fill(distance,W*H,INF);
    distance[start] = 0;
    int front = 0, back = 0, bestDir = -1;
    double bestScore = -1000;
    queue[back++] = start;
    while (front < back) {
        int k = queue[front++];
        double outsideValue = 0;
        for (int d = 0; d < 4; ++d) {
            int n = adj[k][d];
            if (n < 0 || trl[n] >= 0) continue;
            if (own[n] != ME) {
                outsideValue = Math.Max(outsideValue, cellVal(n));
                continue;
            }
            if (distance[n] != INF || (k == start && (d == (pl[ME].dir ^ 1) || deMin[n] <= 1))) continue;
            distance[n] = distance[k] + 1;
            first[n] = k == start ? d : first[k];
            queue[back++] = n;
        }
        if (outsideValue <= 0 || distance[k] + 4 >= remaining) continue;
        // Work within striking distance, leaving room to close small loops.
        double score = 2 * outsideValue - 0.65 * Math.Abs(deMin[k] - 7) - 0.45 * distance[k];
        if (score > bestScore) {
            bestScore = score;
            bestDir = k == start ? -1 : first[k];
        }
    }
    return bestDir;
}

int decide() {
    prepare();
    int remaining = MAX_TURNS - turnNo;
    bool onPlan = head(ME) == expected && turnNo == expectedTurn &&
                        pl[ME].deaths == savedDeaths && pl[ME].tl > 0;
    int safeMove = fallback();
    Choice best=new Choice();
    if (onPlan && canFinishEscape(savedEscape, remaining)) {
        int nextMove=savedEscape[0];
        savedEscape.RemoveAt(0);
        expected = adj[head(ME)][nextMove];
        expectedTurn = turnNo + 1;
        return nextMove;
    }
    if (onPlan && (savedLoop.Count!=0)) {
        if (savedLoop[0].len>0 && decSaved())
            savedLoop.RemoveAt(0);
        if ((savedLoop.Count!=0))
            considerLoop(savedLoop.ToArray(), (int)(savedLoop.Count), remaining, best, 1.02);
    }
    searchAttacks(remaining, best, budget * 0.25);
    searchLoops(remaining, best, budget * 0.70);
    if (remaining > 1) refineLoops(remaining, best);
    int d = best.direction >= 0 ? best.direction : safeMove;
    if (N == 2 && (best.direction < 0 || (best.loop.Count!=0))) {
        int stage = frontierMove(remaining, best.rate);
        if (stage >= 0 && stage != d) { d = stage; best.loop.Clear(); }
    }
    savedLoop=best.loop;
    savedEscape=best.escape;
    expected = adj[head(ME)][d];
    expectedTurn = turnNo + 1;
    savedDeaths = pl[ME].deaths;
    return d;
}


void readGrid(int[] grid) {
 Console.ReadLine();
 for(int y=0;y<H;y++){string row=Console.ReadLine();for(int x=0;x<W;x++)grid[y*W+x]=row[x]=='.'?-1:row[x]-'0';}
}
int mode;
void Play(string[] args) {
 timed=args.Length==0 || args.Length>2;mode=args.Length>0?int.Parse(args[0]):0;
 if(mode==1||mode==4){cfg.positionWeight=4;cfg.frontierRate=1.25;} if(mode==2){cfg.positionWeight=0;cfg.frontierRate=1.25;} if(mode==3){cfg.positionWeight=2;cfg.frontierRate=0;} cfg.refinementTrials=args.Length>1?int.Parse(args[1]):18000;
 var init=Console.ReadLine().Split(' ');W=int.Parse(init[1]);H=int.Parse(init[2]);MAX_TURNS=int.Parse(init[3]);N=int.Parse(init[4]);ME=int.Parse(init[5]);
 margin=N>2 && mode!=4?1:0;overhead=Math.Max(6,Math.Min(20, Math.Min(W,H)*0.5));
 Fill(prot,W*H,-1);
 for(int i=0;i<N;i++){var line=Console.ReadLine().Split(' ');int p=int.Parse(line[1]);spx[p]=int.Parse(line[2]);spy[p]=int.Parse(line[3]);
 for(int y=spy[p]-1;y<=spy[p]+1;y++)for(int x=spx[p]-1;x<=spx[p]+1;x++)if(inb(x,y))prot[y*W+x]=p;}
 for(int k=0;k<W*H;k++)for(int d=0;d<4;d++){int x=k%W+DX[d],y=k/W+DY[d];adj[k][d]=inb(x,y)?y*W+x:-1;}
 string turn; while((turn=Console.ReadLine())!=null) {
 watch.Restart();turnNo=int.Parse(turn.Split(' ')[1]);
 for(int i=0;i<N;i++){var row=Console.ReadLine().Split(' ');int id=int.Parse(row[1]);pl[id]=new Player{x=int.Parse(row[2]),y=int.Parse(row[3]),dir=DC.IndexOf(row[4]),tl=int.Parse(row[5]),area=int.Parse(row[6]),deaths=int.Parse(row[7])};}
 readGrid(own);readGrid(trl);Console.ReadLine();int d=decide();Console.WriteLine(turnNo+" "+DC[d]);}
}
public static void Main(string[] args){new Bot().Play(args);}
}

