# botyy · teamyy 的 C++ 实现（基线 teamyycpp 的优化版，v4）

与 `bots/teamyycpp` 同一套决策流水线（硬安全 → 承诺续行 → 截杀 → 闭环候选 rate 评分 → 兜底），
源码由 `tools/patch_botyy.py` 从基线机械生成（每处替换校验命中次数）。结构：`strategy.hpp`（全部实现，顶部为可调参数区）、
`CMakeLists.txt`、`bot.json`（language: cpp）。依赖：C++17 + CMake 3.16+（Windows 下 `sdk/cpp/build.py` 自动选 MinGW Makefiles）。

## 相对基线的改动（每项都做了换位消融或 SPRT，对手 = 冻结基线 `tools/baselines/teamyycpp_v0`）

| 改动 | 动机（回放实证） | 实测 |
| --- | --- | --- |
| 兜底走法三轮避让 `fallback_()` | 旧版圈地计划失效后只按回家距离选方向，会沿纸带贴近对手被切（R303 第 268~283 回合） | 中性（均分 +17，阵亡持平） |
| 切带返程按真实停机延迟 `RESTART_DELAY = 4` | 对手报废后第 4 回合末才重启 | 中性 |
| 回合数修正 `remaining_ = max_turns - turn + 1` | 第 600 回合还能走一步 | 中性 |
| `time_fraction` 0.78 → 0.70 | 真实 C++ 单回合 10~45 ms，预算从不用满 | 与 0.78 逐局一致 |
| `frontier_threshold` 1.25 → 0.6 | 少换边但不能不换边（0 → −102，1.8 → −31） | 主集 +86，holdout +35 |
| 对手远离/停机时放大圈（`far_touch 12`，`loop_overhead 28`、`position_weight 0`） | 开局和对手停机期是大闭合的唯一窗口，默认参数偏保守 | 912 局均分差稳定 +39、胜率 52.5%（约 +17 Elo） |

## 终测（每图双方各坐一次）

- 终测集 50 图（从未参与调参）：60:40，均分 537.6 vs 483.2（+54）。
- 确认集 100 图：116:84（+59）；holdout 50 图：52:48（+2）；压力集 8 图：10:6（+84，v3 测）。
- 风格变体（各 200 局）：激进 109:91（+52）、保守 107:93（+20）、扩张 114:86（+62）。
- 贪心 bot002 / random：50 胜 0 负，均分 947 / 1086。

## 已尝试并否决（SPRT，`tools/experiments/decisions.json`）

收官一步推演（−39）、Voronoi 卡位（−34）、动态换边门槛（−1）、BFS 逃生（0）、按对手待闭合收益切带（−9）、
搜索加倍（beam 48/40、随机 12000、绕墙 512，−9）、开局放宽 4 回合（+6）、pw3/lo18/随机搜索前三名（细测均回到 +8 以内）、
换边重写（34%）、"修正"1 号座位基线（24%）。同源对手之间只有 `frontier_threshold` 和"远离放大圈"两条是方向一致的信号。

## 可调参数（`struct Settings`，每个字段旁都有 【可调】【调参记录】 注释）

`time_fraction`、`enemy_weight`、`loop_overhead`、`position_weight`、`frontier_threshold`、`cut_targets`、
`random_trials`、`detour_trials`、`sticky_bias`、`far_touch` / `far_loop_overhead` / `far_position_weight`。
按地图分档（开阔图用 1.25）单独看成立，但合并验证未通过，没有上线；原理与数据见 `优化报告.md` 第 6 节。

## 本地运行

```
python -m engine botyy teamyycpp --seed 42
python -m engine teamyycpp botyy --seed 42      # 换位
```