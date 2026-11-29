from pathlib import Path
import re
import sys
p=Path(__file__).resolve().parent
source = Path(sys.argv[1]) if len(sys.argv)>1 else p.parents[2]/'code_match.cpp'
output = Path(sys.argv[2]) if len(sys.argv)>2 else p/'Bot.cs'
s=source.read_text(encoding='utf-8')
s=s[s.index('constexpr int SIDE'):s.index('int main()')]
s=s[:s.index('bool readTerrain()')]+s[s.index('// 这两种距离'):]
s=re.sub(r'//[^\n]*','',s)
s=s.replace('constexpr int DX[]','int[] DX').replace('}, DY[]','}, DY').replace('constexpr char DIRECTIONS[] = "UDLR";','const string DIRECTIONS="UDLR";')
s=s.replace('using Row = uint64_t;', '').replace('Row(1)','1UL').replace('Row ','ulong ')
s=s.replace('constexpr bool ACTIVE_DUEL = false;', 'const bool ACTIVE_DUEL=false;').replace('constexpr bool ACTIVE_DUEL = true;', 'const bool ACTIVE_DUEL=true;')
s=re.sub(r'#ifdef PAPERBOT_TRAINING_BASELINE','\n#if PAPERBOT_TRAINING_BASELINE',s)
s=s.replace('constexpr ', 'const ').replace('enum Tile { Plain, Triple, Boost, Wall };','const int Plain=0,Triple=1,Boost=2,Wall=3;').replace('Tile terrain','int terrain')
s=s.replace('struct Settings {','class Settings {').replace('} settings;', '} Settings settings=new Settings();')
s=re.sub(r'(class Settings \{)(.*?)(\} Settings)', lambda m:m[1]+re.sub(r'\n    (double|int) ',r'\n    public \1 ',m[2])+m[3],s,flags=re.S)
s=s[:s.index('chrono::steady_clock::time_point turnStart;')]+'''Stopwatch clock=new Stopwatch();
double budgetMs;
double elapsedMs() { return clock.Elapsed.TotalMilliseconds; }
'''+s[s.index('struct Move'):]
def record(m):
    name,fields=m.groups()
    decls=[(v,t) for t,names in re.findall(r'(int|bool) ([\w, ]+);', fields) for v in map(str.strip,names.split(','))]
    return 'struct '+name+'{'+''.join('public '+t+' '+v+';' for v,t in decls)+'public '+name+'('+','.join(t+' a'+str(i) for i,(v,t) in enumerate(decls))+'){'+''.join(v+'=a'+str(i)+';' for i,(v,t) in enumerate(decls))+'}}'
s=re.sub(r'struct (Player|Move|Leg|Incoming|SearchNode) \{([^}]+)\};',record,s)
s=s.replace('Move moves[CELLS][4];','Move[][] moves=Enumerable.Range(0,CELLS).Select(k=>new Move[4]).ToArray();')
s=s.replace('vector<Incoming> predecessors[CELLS];','List<Incoming>[] predecessors=Enumerable.Range(0,CELLS).Select(k=>new List<Incoming>()).ToArray();')
s=s.replace('for (auto& list : predecessors)','foreach(var list in predecessors)')
s=s.replace('= {first, last};','= new Move(first,last);').replace('.push_back({cell, d})','.Add(new Incoming(cell,d))')
s=s.replace('struct Loop {','class Loop {').replace('struct Plan {','class Plan {').replace('struct Choice {','class Choice {')
s=s.replace('int turns = 0, landing = -1, deadline = UNREACHABLE;', 'public int turns=0,landing=-1,deadline=UNREACHABLE;')
s=s.replace('vector<int> newTrail;', 'public List<int> newTrail=new List<int>();')
s=s.replace('Leg legs[5]{};', 'public Leg[] legs=new Leg[5]; public Plan Duplicate(){var p=(Plan)MemberwiseClone();p.legs=(Leg[])legs.Clone();return p;}')
s=s.replace('Leg legs[16]{};', 'public Leg[] legs=new Leg[16]; public Plan Duplicate(){var p=(Plan)MemberwiseClone();p.legs=(Leg[])legs.Clone();return p;}')
s=s.replace('int count = 0;','public int count=0;')
s=s.replace('    double rate = 0;', '    public double rate=0;').replace('    int direction = -1;', '    public int direction=-1;')
s=s.replace('    Plan loop;', '    public Plan loop=new Plan();').replace('    vector<int> escape;                 ','    public List<int> escape=new List<int>();                 ')
s=s.replace('static Loop loop;', 'Loop loop=sharedLoop;').replace('unsigned visitedStamp','Loop sharedLoop=new Loop();uint visitedStamp')
s=s.replace('Plan plan;', 'Plan plan=new Plan();').replace('Plan savedLoop;', 'Plan savedLoop=new Plan();').replace('Choice best;', 'Choice best=new Choice();')
s=s.replace('plan = best.loop;', 'plan = best.loop.Duplicate();').replace('best.loop = plan;', 'best.loop = plan.Duplicate();')
s=s.replace('Plan plan = prefix;', 'Plan plan = prefix.Duplicate();')
s=s.replace('Leg& leg = plan.legs[randomBelow(plan.count)];','int index=randomBelow(plan.count); Leg leg=plan.legs[index];').replace('leg.turns = max(1, min(SIDE - 1, leg.turns + randomBelow(9) - 4));','plan.legs[index].turns = max(1, min(SIDE - 1, leg.turns + randomBelow(9) - 4));')
s=re.sub(r'(plan.legs\[[\w.+]+\]) = \{([^}]+)\};',r'\1 = new Leg(\2);',s)
s=s.replace('plan.legs[plan.count] = {d, 1};','plan.legs[plan.count] = new Leg(d,1);')
s=re.sub(r'(tree\[[\w.]+\]) = \{([^}]+)\};',r'\1 = new SearchNode(\2);',s)
s=s.replace('vector<int> path{direction};','List<int> path=new List<int>{direction};')
s=s.replace('static uint32_t state = 2463534242u;', '').replace('int randomBelow(int limit)', 'uint state=2463534242u; int randomBelow(int limit)').replace('state % limit','state % (uint)limit')
s=s.replace('2 + unrestricted[k]', '2 + unrestricted[k]').replace('static int unrestricted[CELLS];','int[] unrestricted=new int[CELLS];')
s=s.replace('int path[]', 'int[] path').replace('int parts[]','int[] parts')
s=s.replace('int end = side + 2','int end = side + 2')
s=s.replace('copy(fixedWall, fixedWall + SIDE, wall);','Array.Copy(fixedWall,wall,SIDE);').replace('reverse(route.begin(), route.end());','route.Reverse();').replace('reverse(path.begin(), path.end());','path.Reverse();')
s=s.replace('fill(visitedStamp, visitedStamp + CELLS, 0u);','Array.Clear(visitedStamp,0,CELLS);')
s=re.sub(r'fill\((\w+), \1 \+ CELLS, ([^\)]+)\)',r'Fill(\1,\2)',s)
s=s.replace('fill(threatDistance, threatDistance + THREAT_STATES, -1)', 'Fill(threatDistance,-1)')
s=s.replace('savedEscape.swap(best.escape);','savedEscape=best.escape;').replace('savedEscape.erase(savedEscape.begin());','savedEscape.RemoveAt(0);')
s=s.replace('const bool*','bool[]').replace('const SearchNode*','SearchNode[]').replace('int* touch','int[] touch')
s=re.sub(r'(?:const )?(Loop|Plan|Choice)&',r'\1',s).replace('vector<int>&','List<int>')
s=re.sub(r'vector<int> (\w+);',r'List<int> \1=new List<int>();',s)
s=re.sub(r'for \((Incoming|int) (\w+) : ([^)]+)\)',r'foreach (\1 \2 in \3)',s)
s=s.replace('size_t action', 'int action').replace('static_cast<int>','(int)').replace('.size()', '.Count').replace('.front()', '[0]').replace('.clear()', '.Clear()').replace('.push_back(', '.Add(')
s=re.sub(r'(!?)([\w.]+)\.empty\(\)',lambda m:'('+m[2]+'.Count'+('!=0' if m[1] else '==0')+')',s)
s=s.replace('if (best.loop.count &&','if (best.loop.count>0 &&').replace('if (savedLoop.count)', 'if (savedLoop.count>0)').replace('|| best.loop.count)', '|| best.loop.count>0)')
s=s.replace('(y ? reachable','(y!=0 ? reachable')
s=s.replace('static_cast<int>', '(int)').replace('__builtin_popcountll','Pop').replace('min(', 'Math.Min(').replace('max(', 'Math.Max(').replace('abs(', 'Math.Abs(')
# Separate fixed arrays and scalar variables in mixed C++ declarations.
def arraydecl(m):
    t,fields=m.groups(); arr=[]; scal=[]
    for field in fields.split(','):
        f=field.strip(); a=re.fullmatch(r'(\w+)\[(\w+)\](?:\{\})?', f)
        if a: arr.append(a[1]+'=new '+t+'['+a[2]+']')
        else: scal.append(f)
    return t+'[] '+','.join(arr)+'; '+(t+' '+','.join(scal)+';' if scal else '')
s=s.replace('int detourId, detourBlocked[CELLS]', 'int detourId; int detourBlocked[CELLS]')
s=re.sub(r'\b(int|double|bool|ulong|uint|Player|SearchNode) (\w+\[\w+\](?:\{\})?(?:,\s*[\w\d\[\]{} =]+)*);',arraydecl,s)
s=s.replace('expectedCell = moves[player[me].cell][d].last;\n        expectedTurn','expectedCell = moves[player[me].cell][escapeDirection].last;\n        expectedTurn').replace('int d = savedEscape[0];','int escapeDirection = savedEscape[0];').replace('        return d;\n    }\n    Choice', '        return escapeDirection;\n    }\n    Choice')
s=s.replace('public public ','public ')
s=s.replace('bool left = tree[cell].outside', 'bool leftHome = tree[cell].outside').replace('(left && owner[step.last]', '(leftHome && owner[step.last]').replace('turns, left || owner[step.last]', 'turns, leftHome || owner[step.last]')
s=s.replace('checked', 'examined')
start=s.index('int cell = start;',s.index('bool[] drawn=new'))
end=s.index('return true;',start)
s=s[:start]+re.sub(r'\bcell\b','waypoint',s[start:end])+s[end:]
output.write_text('using System;\nusing System.Linq;\nusing System.Collections.Generic;\nusing System.Diagnostics;\nclass Bot {\n'+s+(p/'io.cs').read_text(),encoding='utf8')

