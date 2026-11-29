// 本地训练用基线。与比赛版共用 41×41 地形、加速移动、计分和通信。
// 此版本比较朴素，只规划圈地，关闭主动切带、位置奖励与主动换边。
// 用 g++ -std=c++17 -O2 code_optimized.cpp -o baseline.exe 编译。
#define PAPERBOT_TRAINING_BASELINE
#include "code_match.cpp"
