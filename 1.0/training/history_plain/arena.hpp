// Local two-player training rules. Both bots see the same pre-move snapshot.
struct Score { int area[2]{}, deaths[2]{}, closures[2]{}, cuts[2]{}; };
struct Position {
    int w, h, start[2], pos[2], dir[2], own[256], trail[256], protect[256];
    Score score{};
    constexpr int next(int k, int d) const {
        int x=k%w+Bot::DX[d], y=k/w+Bot::DY[d];
        return x>=0 && y>=0 && x<w && y<h ? y*w+x : -1;
    }
    constexpr void init(int width, int height, int layout) {
        w=width; h=height;
        start[0]=1+(layout%2 ? 2 : h/2)*w;
        start[1]=w-2+(layout%2 ? h-3 : h/2)*w;
        for(int k=0;k<w*h;++k) {
            own[k]=trail[k]=protect[k]=-1;
            for(int p=0;p<2;++p)
                if(abs(k%w-start[p]%w)<=1 && abs(k/w-start[p]/w)<=1) own[k]=protect[k]=p;
        }
        for(int p=0;p<2;++p) {pos[p]=start[p];dir[p]=p==0?3:2;}
    }
    constexpr void captured(int p, bool* gain) const {
        bool outside[256]{};
        int queue[256],front=0,back=0;
        for(int k=0;k<w*h;++k) {
            bool edge=k<w||k>=w*(h-1)||k%w==0||k%w==w-1;
            if(edge&&own[k]!=p&&trail[k]!=p) {outside[k]=true;queue[back++]=k;}
        }
        while(front<back) {
            int k=queue[front++];
            for(int d=0;d<4;++d) {
                int n=next(k,d);
                if(n>=0&&!outside[n]&&own[n]!=p&&trail[n]!=p) {outside[n]=true;queue[back++]=n;}
            }
        }
        for(int k=0;k<w*h;++k)
            gain[k]=own[k]!=p && !outside[k] && (protect[k]<0||protect[k]==p);
    }
    constexpr void move(int a, int b) {
        int moves[2]={a,b}, dest[2];
        bool dead[2]{},hasTrail[2]{},close[2]{},gain[2][256]{};
        for(int k=0;k<w*h;++k) if(trail[k]>=0) hasTrail[trail[k]]=true;
        for(int p=0;p<2;++p) {
            dest[p]=next(pos[p],moves[p]);
            dead[p]=dest[p]<0||moves[p]==(dir[p]^1)||(dest[p]>=0&&trail[dest[p]]==p);
        }
        if(dest[0]>=0&&dest[1]>=0&&(dest[0]==dest[1]||(dest[0]==pos[1]&&dest[1]==pos[0]))) {
            dead[0]=dead[1]=true;
        }
        bool cut[2]{};
        for(int p=0;p<2;++p) if(!dead[p] && trail[dest[p]]==1-p) cut[1-p]=true;
        for(int p=0;p<2;++p) {
            if(cut[1-p]) ++score.cuts[p];
            dead[p]=dead[p]||cut[p];
            if(dead[p]) {
                pos[p]=start[p];dir[p]=p==0?3:2;++score.deaths[p];
            } else {
                pos[p]=dest[p];dir[p]=moves[p];
                if(own[pos[p]]!=p) trail[pos[p]]=p;
                else close[p]=hasTrail[p];
            }
        }
        for(int p=0;p<2;++p) if(close[p]) {captured(p,gain[p]);++score.closures[p];}
        for(int k=0;k<w*h;++k) {
            if(gain[0][k]!=gain[1][k]) own[k]=gain[0][k]?0:1;
            if(trail[k]>=0 && (dead[trail[k]]||close[trail[k]])) trail[k]=-1;
        }
    }
    constexpr void load(Bot& b, int p, int turn) const {
        b.ME=p;b.turnNo=turn;
        int area[2]{},length[2]{};
        for(int k=0;k<w*h;++k) {
            b.own[k]=own[k];b.trl[k]=trail[k];b.prot[k]=protect[k];
            if(own[k]>=0) ++area[own[k]];
            if(trail[k]>=0) ++length[trail[k]];
        }
        for(int j=0;j<2;++j)
            b.pl[j]={pos[j]%w,pos[j]/w,dir[j],length[j],area[j],score.deaths[j]};
    }
};
// Patrol a long rectangle and take immediately adjacent cuts.
constexpr int raid(const Position& g, int p, int& phase) {
    int origin=g.start[p], farX=p==0?g.w-3:2;
    int sideY=origin/g.w<g.h/2?g.h-2:1;
    int targets[4]={farX+(origin/g.w)*g.w,farX+sideY*g.w,origin%g.w+sideY*g.w,origin};
    if(g.pos[p]==targets[phase]) phase=(phase+1)%4;
    int best=g.dir[p],score=-100000;
    for(int d=0;d<4;++d) {
        int n=g.next(g.pos[p],d);
        if(d==(g.dir[p]^1)||n<0||g.trail[n]==p) continue;
        int target=targets[phase];
        int s=-4*(abs(n%g.w-target%g.w)+abs(n/g.w-target/g.w))+(d==g.dir[p]);
        if(g.trail[n]==1-p) s+=1000;
        if(n==g.pos[1-p]) s-=100;
        if(s>score) {score=s;best=d;}
    }
    return best;
}
constexpr Score match(int w, int h, int layout, int side, int seed, int turns, int trials, int variant) {
    Position game{};game.init(w,h,layout);
    Bot agents[2]{};
    for(int p=0;p<2;++p) {
        Bot& b=agents[p]; b.W=w;b.H=h;b.N=2;b.MAX_TURNS=turns;
        b.margin=(p==side && variant==1)?1:0;b.EW=b.cfg.enemyCellValue;
        b.overhead=max(6.0,min(20.0,min(w,h)*0.5));b.budget=180; if(p==side && variant==2) b.overhead=3.0;
        b.cfg.refinementTrials=trials; if(variant==4 && p==side) b.cfg.cutTargets=0;
        b.state=2463534242u+static_cast<unsigned>(17*seed+313*p);
        for(int j=0;j<2;++j) {b.spx[j]=game.start[j]%w;b.spy[j]=game.start[j]/w;}
        for(int k=0;k<w*h;++k) for(int d=0;d<4;++d) b.adj[k][d]=game.next(k,d);
    }
    int phase=0;
    for(int turn=0;turn<turns;++turn) {
        game.load(agents[0],0,turn);game.load(agents[1],1,turn);
        int foe=1-side;
        int a=variant>=3&&foe==0?raid(game,0,phase):agents[0].decide();
        int b=variant>=3&&foe==1?raid(game,1,phase):agents[1].decide();
        int deaths=game.score.deaths[foe];
        game.move(a,b);
        if(game.score.deaths[foe]>deaths) phase=0;
    }
    for(int k=0;k<w*h;++k) if(game.own[k]>=0) ++game.score.area[game.own[k]];
    return game.score;
}
constexpr unsigned long long encode(Score s) {
    unsigned long long value=0;
    for(int p=0;p<2;++p) value=value*256+s.area[p];
    for(int p=0;p<2;++p) value=value*256+s.deaths[p];
    for(int p=0;p<2;++p) value=value*256+s.closures[p];
    return value;
}

constexpr unsigned long long report(Score s,int variant) {
    unsigned long long base=encode(s);
    return variant>=3?(base*256+s.cuts[0])*256+s.cuts[1]:base;
}
