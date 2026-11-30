# botyy · teamyy 的 C++ 实现（基线 teamyycpp 的优化版）

与 `bots/teamyycpp` 同一套决策流水线（硬安全 → 承诺续行 → 截杀 → 闭环候选 rate 评分 → 兜底），
在同一份 `strategy.hpp` 上做了 3 处有实测数据支撑的改动，其余参数见文末。代码结构：
`strategy.hpp`（全部实现，顶部为可调参数区）、`CMakeLists.txt`、`bot.json`（language: cpp）。
依赖：C++17 编译器 + CMake 3.16+（Windows 用 MinGW-w64 时 `sdk/cpp/build.py` 会自动选 MinGW Makefiles）。

## 相对基线的改动（每项都做了 50 局换位消融，对手是冻结基线 teamyycpp_v0）

| 改动 | 动机（回放实证） | 实测（A = 改动版，50 局） |
| --- | --- | --- |
| 兜底走法三轮避让 `fallback_()` | 旧版圈地计划失效后只按回家距离选方向，会沿着纸带继续贴近对手被切（R303 第 277~283 回合逐格回放；镜像局每方每局阵亡 0.8 次，全部是被切） | 胜率 25:25 持平，均分 415.8 vs 398.5；按回放重新统计阵亡 42 vs 40，持平 |
| 切带返程按真实停机延迟 `RESTART_DELAY = 4` | 对手报废后第 4 回合末才重启，旧版按 `cut_turn + r` 算威胁，白放弃 4 回合返程余量 | 与回合数修正合并测 25:25，均分 416.5 vs 407.9 |
| 回合数修正 `remaining_ = max_turns - turn + 1` | 第 600 回合其实还能走一步 | 与上一行合并测量 |
| 搜索预算 `time_fraction` 0.78 → 0.70 | 真实 C++ 单回合平均 10 ms、最慢 45 ms，预算从不用满；留超时余量 | 50 局与 0.78 逐局一致 |

## 已尝试并否决的改动（数据在 tools/experiments）

- **换边重写**（按敌情远近来选目标边界并记住目标）：17/50 = 34%。离开争议区去远处开圈，等于把中线送给对手。
- **“修正”1 号座位分差基线**：12/50 = 24%。原写法 `diff_after_fill_` 用 0 号方基线、`base_diff_` 也是 0 号方视角，两者相减正好抵消，本来就对；改了反而让 1 号位把领先分当负收益。

## 参数调优结论（50 局换位，对手 = 冻结基线）

- `frontier_threshold` 是唯一有明确趋势的参数：1.25 → +17 分差；0.9 → +19；0.75 → +54；**0.6 → +86（38 胜 12 负）**；
  0.45 → +11；0.3 → +5；0（从不换边）→ −102；1.8 → −31；2.5 → −36。botyy 默认改为 0.6。
- 样本外验证：15 张 holdout 图 +33（17 胜 13 负）、8 张压力图 +84（10 胜 6 负）、另 10 个新种子 −16（8 胜 12 负）。
  合计 25 图 50 局约 +13、25:25 —— **对同源基线的优势在样本外只有弱正、处于噪声边缘**，主集 +86 含乐观成分。
- 对不同对手：对贪心 bot002 均分 946.7 vs 基线 844.4（+102），对 random 1085.8 vs 920.8（+165），两者都是 50 胜 0 负。
- 其它参数（enemy_weight、loop_overhead、position_weight、cut_targets、random_trials、detour_trials、sticky_bias）
  单因素都在 ±65 噪声带内、按地图特征分桶后正负翻转，不采用；`position_weight=0`（−142）和 `frontier_threshold=0`（−102）明显变差，不要用。

## 可调参数（`struct Settings`，每个字段旁都有 【可调】 注释）

`time_fraction`、`enemy_weight`、`loop_overhead`、`position_weight`、`frontier_threshold`、`cut_targets`、
`random_trials`、`detour_trials`、`sticky_bias`，以及按地图特征自动切换的配置（见 `优化报告.md`）。

## 本地运行

```
python -m engine botyy teamyycpp --seed 42
python -m engine teamyycpp botyy --seed 42      # 换位
```