"""Prepare independent bot instances from the competition source for fixed-work self-play."""
import re
from pathlib import Path

base=Path(__file__).resolve().parent
s=(base/'code_optimized.cpp').read_text(encoding='utf-8')
s=s[s.index('struct Settings'):s.index('int main()')]
s=s[:s.index('chrono::steady_clock::time_point')]+'double elapsedMs() { return 0.0; }\n'+s[s.index('bool inb('):]
s=s[:s.index('bool readBoard(')]+s[s.index('struct Sim'):]
s=re.sub(r'^const (int (?:DX|DY|INF)|char DC)',r'static constexpr \1',s,flags=re.M)
s=s.replace('static unsigned int stamp','unsigned int stamp').replace('static AttackTree','AttackTree')
s=s.replace('    static uint32_t state = 2463534242u;', '').replace('unsigned randomBelow', 'uint32_t state = 2463534242u;\nunsigned randomBelow')
s=re.sub(r'^(?:inline )?(int|bool|double|void|unsigned|u64) (\w+)\(',r'constexpr \1 \2(',s,flags=re.M)
includes='''#ifdef PAPERBOT_FRONTEND
#include "shim.hpp"
#else
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <vector>
#endif
'''
(base/'bot.hpp').write_text(includes+'using namespace std;\nstruct Bot {\n'+s+'\n};\n',encoding='utf-8')

