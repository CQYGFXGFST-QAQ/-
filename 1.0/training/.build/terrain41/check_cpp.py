from pathlib import Path
import argparse
import re
import shutil
import subprocess
p=Path(__file__).parent
parser=argparse.ArgumentParser(description='生成策略断言，可用 Clang 同时核验完整源码与编译期行为')
parser.add_argument('--source',type=Path,default=Path('code_match.cpp'))
parser.add_argument('--verify',action='store_true')
args=parser.parse_args()
s=args.source.read_text(encoding='utf8')
s=s[s.index('constexpr int SIDE'):s.index('int main()')]
s=s[:s.index('chrono::steady_clock::time_point turnStart;')]+'double budgetMs=39; constexpr double elapsedMs(){return 0;}\n'+s[s.index('// 一条指令是一回合。'):]
s=s[:s.index('bool readTerrain()')]+s[s.index('// 这两种距离'):]
s=s.replace('static int unrestricted[CELLS];','int unrestricted[CELLS];').replace('static Loop loop;','Loop loop;')
s=s.replace('    static uint32_t state = 2463534242u;', '').replace('int randomBelow(int limit)', 'uint32_t state=2463534242u;\nint randomBelow(int limit)')
s=re.sub(r'^constexpr (int|char|bool|Row) ',r'static constexpr \1 ',s,flags=re.M)
s=re.sub(r'^(int|bool|void|Row|double) (\w+)\(',r'constexpr \1 \2(',s,flags=re.M)
fixtures=r'''
constexpr bool movement() {
    Bot b{};int start=10*41+9;b.terrain[start+1]=Bot::Boost;b.terrain[start+2]=Bot::Boost;
    b.buildMovement();
    if(b.moves[start][3].first!=start+1||b.moves[start][3].last!=start+2)return false;
    b.terrain[start+2]=Bot::Wall;b.buildMovement();
    return b.moves[start][3].first==start+1&&b.moves[start][3].last==-1;
}
constexpr bool threatAndHome() {
    Bot b{};b.me=0;b.opponent=1;int k=10*41+9;
    fill(b.owner,b.owner+b.CELLS,-1);fill(b.trail,b.trail+b.CELLS,-1);
    b.player[1]={k,3,0,0,0};b.player[0]={k+10,2,0,0,0};
    b.owner[k+2]=0;b.terrain[k+1]=Bot::Boost;b.buildMovement();b.prepareDistances();
    return b.enemyTouch[k+1]==1&&b.enemyTouch[k+2]==1&&b.homeTurns[k]==1;
}
constexpr bool points() {
    Bot b{};b.me=0;b.opponent=1;
    fill(b.owner,b.owner+b.CELLS,-1);fill(b.trail,b.trail+b.CELLS,-1);fill(b.protectedBy,b.protectedBy+b.CELLS,-1);
    int k=10*41+10;
    b.owner[k]=1;b.terrain[k]=Bot::Triple;
    b.terrain[k+1]=Bot::Wall;b.owner[k-1]=b.owner[k-41]=b.owner[k+41]=0;
    b.prepareRows();Bot::Loop loop{};
    double expected=3*b.settings.enemyWeight;
    if(b.enclosedGain(loop)!=expected||b.scoreOfCell(k)!=expected||b.scoreOfCell(k+1)!=0)return false;
    b.protectedBy[k]=1; b.prepareRows();return b.enclosedGain(loop)==0;
}
constexpr bool loopPath() {
    Bot b{};b.me=0;b.opponent=1;int k=10*41+9;
    fill(b.owner,b.owner+b.CELLS,-1);fill(b.trail,b.trail+b.CELLS,-1);
    b.player[0]={k,3,0,0,0};b.owner[k]=b.owner[k+3]=0;b.terrain[k+1]=Bot::Boost;b.buildMovement();
    Bot::Plan plan{};plan.legs[0]={3,-1};plan.count=1;Bot::Loop loop{};
    if(!b.simulateLoop(plan,loop)||loop.turns!=2||loop.landing!=k+3||loop.newTrail.size()!=2)return false;
    b.trail[k+1]=0;return !b.simulateLoop(plan,loop);
}
constexpr bool blockedEscape() {
    Bot b{};b.me=0;b.opponent=1;int k=10*41+9;
    fill(b.owner,b.owner+b.CELLS,-1);fill(b.trail,b.trail+b.CELLS,-1);fill(b.respawnTouch,b.respawnTouch+b.CELLS,100);
    b.terrain[k+1]=Bot::Boost;b.terrain[k-41]=b.terrain[k+41]=Bot::Wall;b.owner[k+2]=0;b.buildMovement();
    bool blocked[Bot::CELLS]{};vector<int> route;
    if(!b.findEscape(k,3,blocked,1,100,route,20)||route.size()!=1)return false;
    blocked[k+1]=true;return !b.findEscape(k,3,blocked,1,100,route,20);
}
static_assert(movement());static_assert(threatAndHome());static_assert(points());static_assert(loopPath());static_assert(blockedEscape());
'''
if 'void tryDetour(' in s:
    fixtures += r'''
constexpr bool returnAroundWall() {
    Bot b{};
    b.me=0; b.opponent=1; int start=10*41+10;
    fill(b.owner,b.owner+b.CELLS,-1); fill(b.trail,b.trail+b.CELLS,-1);
    fill(b.protectedBy,b.protectedBy+b.CELLS,-1);
    b.owner[start]=0; b.player[0]={start,3,0,1,0}; b.player[1]={35*41+35,0,0,0,0};
    b.terrain[start+1]=Bot::Boost; b.terrain[start+3]=Bot::Wall;
    b.buildMovement(); b.prepareDistances(); b.prepareRows();
    Bot::Plan prefix{}; prefix.legs[0]={3,1}; prefix.count=1; Bot::Choice result{};
    b.tryDetour(prefix,result,2);
    if(result.direction!=3 || result.rate<=0 || result.loop.count<3) return false;
    Bot::Loop loop{};
    if(!b.simulateLoop(result.loop,loop) || loop.landing!=start || loop.deadline<=loop.turns) return false;
    b.terrain[start+2+41]=Bot::Wall; b.terrain[start+2-41]=Bot::Wall;
    b.buildMovement(); b.prepareDistances(); b.prepareRows();
    Bot::Choice trapped{}; b.tryDetour(prefix,trapped,2);
    return trapped.direction<0;
}
static_assert(returnAroundWall());
'''
if 'void searchBeam(' in s:
    fixtures += r'''
constexpr bool beamBeforeEnd() {
    Bot b{}; b.me=0; b.opponent=1; int start=10*41+10;
    fill(b.owner,b.owner+b.CELLS,-1); fill(b.trail,b.trail+b.CELLS,-1);
    fill(b.protectedBy,b.protectedBy+b.CELLS,-1);
    b.owner[start]=0; b.player[0]={start,3,0,1,0}; b.player[1]={35*41+35,0,0,0,0};
    b.terrain[start+1]=Bot::Boost; b.terrain[start+3]=Bot::Wall;
    b.turnNumber=b.TURNS-6; b.buildMovement(); b.prepareDistances(); b.prepareRows();
    Bot::Choice best{}; b.searchBeam(best); Bot::Loop loop{};
    if(best.direction<0 || !b.simulateLoop(best.loop,loop) || loop.turns>6 || loop.landing!=start) return false;
    b.turnNumber=b.TURNS-1; Bot::Choice tooLate{}; b.searchBeam(tooLate);
    return tooLate.direction<0;
}
static_assert(beamBeforeEnd());
'''
(p/'terrain_checks.cpp').write_text('#include "include/shim.hpp"\nusing namespace std;\nstruct Bot {\n'+s+'\n};\n'+fixtures,encoding='utf8')
if args.verify:
    bundled=sorted((Path.home()/'.vscode/extensions').glob('ms-vscode.cpptools-*/LLVM/bin/clang-tidy.exe'))
    tool=shutil.which('clang-tidy') or (str(bundled[-1]) if bundled else None)
    if not tool:
        parser.error('找不到 clang-tidy')
    for path,lang in ((args.source,'c++17'), (p/'terrain_checks.cpp','c++20')):
        subprocess.run([tool,str(path.resolve()),'--checks=-*,clang-diagnostic-*','--allow-no-checks','--quiet','--',
                        '-std='+lang, '-fconstexpr-steps=3000000','-I'+str((p/'include').resolve())],check=True)

