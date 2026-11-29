#include "bot.hpp"
#include "arena.hpp"
constexpr bool headCollision() {
    Position g{}; g.init(9,7,0); g.pos[0]=3+3*g.w; g.pos[1]=5+3*g.w;
    g.move(3,2);
    return g.pos[0]==g.start[0] && g.pos[1]==g.start[1] && g.score.deaths[0]==1 && g.score.deaths[1]==1;
}
constexpr bool cutBeforeClosure() {
    Position g{};g.init(9,7,0);
    g.pos[0]=4+3*g.w;g.dir[0]=2;g.pos[1]=3+2*g.w;g.dir[1]=1;
    g.own[3+3*g.w]=0;g.trail[3+3*g.w]=0;
    // Use a separate existing trail cell so the victim can independently return home.
    g.trail[3+3*g.w]=-1; g.pos[1]=4+2*g.w;g.trail[g.pos[0]]=0; g.trail[5+3*g.w]=0;
    g.move(2,1);
    return g.score.cuts[1]==1 && g.score.deaths[0]==1 && g.score.closures[0]==0 && g.trail[4+3*g.w]==1 && g.trail[5+3*g.w]<0;
}
constexpr bool checkCapture() {
    Position g{};g.init(9,7,0);g.pos[0]=2+1*g.w;g.dir[0]=2;
    int rim[]={3+2*9,3+1*9,2+1*9,1+1*9};
    for(int k:rim)g.trail[k]=0;
    g.pos[0]=1+1*g.w;g.dir[0]=2;
    g.move(1,2);
    return g.score.closures[0]==1 && g.own[3+1*g.w]==0 && g.trail[2+1*g.w]<0;
}
static_assert(headCollision());
static_assert(cutBeforeClosure());
static_assert(checkCapture());

