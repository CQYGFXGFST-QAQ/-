# teamyycpp · teamyy 的 C++ 实现

- 与 `bots/teamyy`（Python）策略逐行对应：同一决策流水线（硬安全 → 承诺续行 → 截杀 → 闭环候选 rate 评分 → 兜底向外探/领地游走），同一参数基准。
- 代码结构：`strategy.hpp`（全部实现，顶部为可调参数区）、`CMakeLists.txt`（注册源文件）、`bot.json`（language: cpp）。
- 依赖：C++17 编译器（MSVC / MinGW / Clang）与 CMake 3.16+；SDK 走 `sdk/cpp` 的二进制帧 + `cpp_gateway` HTTP 服务，与引擎跨语言对战。
- 构建/运行：在材料包根目录 `python -m engine teamyycpp team010 --seed 1`（引擎会自动调用 CMake 构建）。

## 参数（strategy.hpp 顶部 constexpr 区）

与 `bots/teamyy/params.py` 同名同义：`MAX_CANDIDATES`、`MAX_INNER`、`SIZES`、`STAIRS`、`P_EW2`、`P_C0`、`P_STICKY`、`P_MARGIN`、`ESCAPE_BUFFER`、`P_RISK_PENALTY`、`P_HUNT_RANGE`、`P_HUNT_W`、`LEAD/TRAIL_HUNT_W`、`OPENING/ENDGAME/TAIL_TURNS`、`OPENING_C0_BONUS`、`LEAD/TRAIL_MARGIN`、`LEAD_C0_MULT`、`TRAIL_C0_DIV`、`TAIL_RATE_MULT`、`STAY_DEPTH`、`P_GUARD_RADIUS`。

## 基准战绩（seeds 1–50 × 先后手 = 100 局，vs team010）

- **64/100 = 64%**（先手 32/50、后手 32/50），0 错误；平均分：先手 645 vs 530、后手 632 vs 552。
- 对照：Python 版 40 候选 = 62/100（后手 56%）；Python 80 候选 = 56/100（22 次超时拖累）。
- 决策按"候选数"确定性截断（不用墙钟），同图同顺序结果可复现。40 候选时与 Python 版逐分一致（对拍过 seeds 1–3）。
- 单回合平均耗时约 5ms（600 回合累计 ~3s），200ms 上限余量充足，`MAX_CANDIDATES` 还能继续加大。

