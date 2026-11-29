#include <cstdio>
#include <cstdlib>
#include "bot.hpp"
#include "arena.hpp"

int main(int argc, char** argv) {
    if (argc != 9) return 2;
    int w=std::atoi(argv[1]), h=std::atoi(argv[2]), layout=std::atoi(argv[3]);
    int side=std::atoi(argv[4]), seed=std::atoi(argv[5]), turns=std::atoi(argv[6]);
    int trials=std::atoi(argv[7]), variant=std::atoi(argv[8]);
    if (w<7 || h<6 || w>48 || h>48 || w*h>255 || side<0 || side>1 ||
        seed<0 || seed>1000000 || turns<1 || turns>250 || trials<0 || trials>18000 ||
        variant<1 || variant>4) return 2;
    auto result=match(w,h,layout,side,seed,turns,trials,variant);
    std::printf("%llu\n",report(result,variant));
    return 0;
}

