from pathlib import Path
import subprocess, sys
root=Path.cwd()
base=Path(__file__).parent
sys.path.insert(0,str(root/'training'))
from game import Game, make_start, config_for
for label,filename,mode in [('baseline','code_optimized.cpp','0'),('candidate','code_match.cpp','1')]:
    generator=(root/'training/generate_bot.py').read_text()
    generator=generator.replace("base=Path(__file__).resolve().parent","base=Path(r'"+str(root/'training')+"')").replace("base.parent/'code_optimized.cpp'","base.parent/'"+filename+"'").replace("(base/'bot.hpp')","(Path(r'"+str(base)+"')/'"+label+".hpp')")
    exec(generator,{'__file__':str(base/'validate.py')})
    cpp=['#include "'+label+'.hpp"']
    for seed,players in [(4,2),(17,4),(9,2)]:
        cfg=config_for(players);spawns,dirs=make_start(seed,cfg);g=Game(cfg,spawns,dirs)
        init=f'INIT {g.W} {g.H} 600 {players} 0 200 1000\n'+''.join(f'S {i} {x} {y}\n' for i,(x,y) in enumerate(spawns))
        bp=subprocess.Popen([str(base/('final_match.exe' if label=='candidate' else 'baseline.exe')),mode,'128'],stdin=subprocess.PIPE,stdout=subprocess.PIPE,text=True)
        bp.stdin.write(init)
        name=f'case_{seed}'
        out=[f'constexpr bool {name}() {{ Bot b{{}}; b.W={g.W}; b.H={g.H}; b.N={players}; b.ME=0;b.MAX_TURNS=600;b.budget=180;b.EW=2.5;b.margin={int(players>2)};b.overhead=20;b.cfg.refinementTrials=128;']
        out.append('for(int k=0;k<b.W*b.H;++k){b.prot[k]=b.own[k]=b.trl[k]=-1;for(int d=0;d<4;++d){int x=k%b.W+b.DX[d],y=k/b.W+b.DY[d];b.adj[k][d]=b.inb(x,y)?y*b.W+x:-1;}}')
        for p,(x,y) in enumerate(spawns):out.append(f'b.spx[{p}]={x};b.spy[{p}]={y};')
        for k,v in enumerate(g.protected):
            if v>=0:out.append(f'b.prot[{k}]={v};')
        prev_o=[-1]*len(g.owner);prev_t=prev_o.copy()
        for turn in range(5):
            bp.stdin.write(g.state_text(turn));bp.stdin.flush();d=bp.stdout.readline().split()[1]
            for k,(a,t) in enumerate(zip(g.owner,g.trail)):
                if a!=prev_o[k]:out.append(f'b.own[{k}]={a};')
                if t!=prev_t[k]:out.append(f'b.trl[{k}]={t};')
            prev_o=g.owner.copy();prev_t=g.trail.copy()
            for p,(x,y) in enumerate(g.pos):
                fields=[x,y,'UDLR'.index(g.dir[p]),len(g.trails[p]),g.areas()[p],g.deaths[p]]
                out.append(f'b.pl[{p}]={{'+','.join(map(str,fields))+'};')
            out.append(f'b.turnNo={turn};if(b.decide()!={"UDLR".index(d)})return false;')
            g.step([d]+[None]*(players-1))
        bp.stdin.close();bp.wait()
        cpp+=out+['return true;}','static_assert('+name+'());']
    (base/(label+'_check.cpp')).write_text('\n'.join(cpp))

