from pathlib import Path
import re
p=Path(__file__).parent
import sys
s=Path(sys.argv[1] if len(sys.argv)>1 else 'code_match.cpp').read_text(encoding='utf8')
s=s[s.index('struct Sim {'):s.index('int main()')]
rep={
'struct Sim':'class Sim','struct Choice':'class Choice','struct AttackTree':'class AttackTree',
'int L = 0, nt = 0;':'public int L, nt;',
'int tcells[5 * SIDE + 1];':'public int[] tcells=new int[5*SIDE+1];',
'struct Cut { int cell, enemy, steps, first; };':'struct Cut { public int cell, enemy, steps, first; public Cut(int k,int e,int s,int f){cell=k;enemy=e;steps=s;first=f;} }',
'int parentDir[MAXC], depth[MAXC];':'public int[] parentDir=new int[MAXC],depth=new int[MAXC];',
'double rate = 0;':'public double rate = 0;','int direction = -1;':'public int direction = -1;',
'vector<Leg> loop;':'public List<Leg> loop=new List<Leg>();',
'    vector<int> escape;\n};':'    public List<int> escape=new List<int>();\n};',
'static unsigned int stamp[MAXC], generation;':'uint[] stamp=new uint[MAXC]; uint generation;',
'typedef unsigned long long u64;':'','inline ':'','1ULL':'1UL','0ULL':'0UL',
'u64 rOwnMe[48], rTrlMe[48], rNeuNP[48], rEneNP[48], rFull;':'ulong[] rOwnMe=new ulong[48],rTrlMe=new ulong[48],rNeuNP=new ulong[48],rEneNP=new ulong[48]; ulong rFull;',
'u64 wall[48], reach[48];':'ulong[] wall=sharedWall,reach=sharedReach;',
'Sim s;':'Sim s=sharedSim;', 'Choice best;':'Choice best=new Choice();','static AttackTree trees[4];':'AttackTree[] trees=sharedTrees;',
'unsigned randomBelow(unsigned limit)':'int randomBelow(int limit)','static uint64_t':'ulong','static uint32_t state = 2463534242u;':'','return state % limit;':'return (int)(state % (uint)limit);',
'int queue[MAXC], front = 0, back = 0;':'int[] queue=new int[MAXC]; int front=0,back=0;',
'int first[4], count = 0;':'int[] first=new int[4]; int count=0;',
'int counts[4] = {}, queue[MAXC], front = 0, back = 0;':'int[] counts=new int[4],queue=new int[MAXC]; int front=0,back=0;',
'int queue[MAXC], parent[MAXC], front = 0, back = 0;':'int[] queue=new int[MAXC],parent=new int[MAXC]; int front=0,back=0;',
'Leg legs[3] = {{first, a}, {side, -1}, {first ^ 1, -1}};':'Leg[] legs={new Leg(first,a),new Leg(side,-1),new Leg(first^1,-1)};',
'legs[j] = {d, j == n - 1 ? -1 : 1 + static_cast<int>(randomBelow(span))};':'legs[j]=new Leg(d,j==n-1?-1:1+randomBelow(span));',
'cuts.push_back({k, e, steps, first});':'cuts.Add(new Cut(k,e,steps,first));',
'stable_sort(cuts.begin(), cuts.end(), [](const Cut& a, const Cut& b) { return a.steps < b.steps; });':'cuts=cuts.OrderBy(c=>c.steps).ToList();',
'reverse(route.begin(), route.end());':'route.Reverse();','best.loop.assign(legs, legs + n);':'best.loop.Clear(); for(int z=0;z<n;z++) best.loop.Add(legs[z]);',
'copy(best.loop.begin(), best.loop.end(), legs);':'best.loop.CopyTo(legs);','savedLoop.swap(best.loop);':'savedLoop=best.loop;','savedEscape.swap(best.escape);':'savedEscape=best.escape;',
'savedLoop.data()':'savedLoop.ToArray()','savedLoop.front().len > 0 && --savedLoop.front().len == 0':'savedLoop[0].len>0 && decSaved()',
'savedLoop.erase(savedLoop.begin());':'savedLoop.RemoveAt(0);','savedEscape.erase(savedEscape.begin());':'savedEscape.RemoveAt(0);',
'fill(stamp, stamp + MAXC, 0u);':'Array.Clear(stamp,0,MAXC);',
'int d = savedEscape.front();':'int nextMove=savedEscape[0];','expected = adj[head(ME)][d];\n        expectedTurn':'expected = adj[head(ME)][nextMove];\n        expectedTurn','        return d;\n    }\n    if (onPlan':'        return nextMove;\n    }\n    if (onPlan',
'if (enc)':'if (enc!=0)','if (!change)':'if (change==0)','__builtin_popcountll':'Pop',
}
rep['int landing = -1;']='public int landing = -1;'
rep['int distance[MAXC], first[MAXC], queue[MAXC];']='int[] distance=new int[MAXC],first=new int[MAXC],queue=new int[MAXC];'
for a,b in rep.items(): s=s.replace(a,b)
s=re.sub(r'(bool|int|Leg) (\w+)\[([A-Z0-9]+)\](?: = \{\})?;',r'\1[] \2=new \1[\3];',s)
s=re.sub(r'fill\(([\w.]+), \1 \+ W \* H, ([\w-]+)\);',r'Fill(\1,W*H,\2);',s)
s=re.sub(r'for \((?:const )?(\w+)&? (\w+) : ([^\)]+)\)',r'foreach (\1 \2 in \3)',s)
s=re.sub(r'const (Leg|bool|int)\*',r'\1[]',s)
s=re.sub(r'(?:const )?vector<(\w+)>&',r'List<\1>',s)
s=re.sub(r'vector<(\w+)> (\w+);',r'List<\1> \2=new List<\1>();',s)
s=re.sub(r'(?:const )?(Sim|Choice|Cut|AttackTree)&',r'\1',s)
s=s.replace('const double value','double value').replace('const int spawn','int spawn').replace('const bool onPlan','bool onPlan')
s=s.replace('static_cast<int>','(int)').replace('.size()', '.Count').replace('.front()', '[0]').replace('.clear()', '.Clear()').replace('.push_back(', '.Add(')
s=re.sub(r'(!?)([\w.]+)\.empty\(\)',lambda m:'('+m[2]+'.Count'+('!=0' if m[1] else '==0')+')',s)
s=s.replace('u64','ulong').replace('min(', 'Math.Min(').replace('max(', 'Math.Max(').replace('abs(', 'Math.Abs(')
(p/'Bot.cs').write_text((p/'head.cs').read_text()+s+(p/'tail.cs').read_text())

