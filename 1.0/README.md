# PaperBotTraining —— 41×41 双人圈地机器人

这个目录是圈地比赛机器人的源码、本地规则引擎、训练选型工具和全部实验记录。比赛只需提交 `code_match.cpp` 一个文件。

当前比赛版本 `beamfar`：600 回合、41×41 中心对称地形（三分格、加速格、墙）。在 15 张从未参与选型的终测图上对训练前的原版 23 胜 7 负，没有一张图被双杀；120 局终测 0 超时、0 错误。策略、参数和实验数据见 [圈地策略说明.md](圈地策略说明.md)。

## 目录一览

```
code_match.cpp                 比赛入口（唯一需要提交的文件）
code_optimized.cpp             训练基线：宏关闭切带、位置奖励、换边，只做圈地
README.md                      本文件
圈地策略说明.md                 策略、参数、实验记录、局限
training/
  game.py                      41×41 规则引擎（移动、撞头、切带、封口、加速子步）
  referee.py                   裁判通信：进程、计时、错误累计、判负
  engine_matches.py            一局对局的编排与逐局指标记录
  train.py                     命令行入口：按种子交换出生位批量对战
  test_terrain.py              9 项规则回归
  local_match.exe              发布版 Windows 测试程序（C# 构建）
  local_baseline.exe           对应的纯圈地基线（C# 构建）
  terrain41_results.csv        早期 12 局地形验证结果
  terrain41_duels.csv          早期普通盘对局结果
  训练报告.md                   早期 12 局验证报告
  引擎实战报告.md               报告索引
  .build/terrain41/
    port.py                    C++ 决策源码 → C# 的转译器（本机无 g++ 时的对局路线）
    io.cs                      转译时拼接的 C# 通信外壳
    include/                   转译与编译期断言用的最小标准库垫片
    check_cpp.py               生成 7 项编译期断言；--verify 时用 clang-tidy 核验完整源码
    terrain_checks.cpp         由 check_cpp.py 每次运行生成
    plain_smoke.csv            普通盘（无 TERRAIN 消息）冒烟结果
  ladder/
    maps/                      固化地图：train / confirm / final / stress 各 15 张，含哈希索引
    models/                    保留的模型快照（源码、Windows 程序、构建哈希）
    rounds/                    每组 30 局的逐局记录与元数据（108 组）
    analysis/                  死亡原因回放等分析数据
    benchmark.py               固化地图、构建快照、断点续跑 30 局、一键重建
    iterate.py                 全部挑战特性的定义 + 晋制循环
    refine.py                  搜索方法比较 + 参数粗调/细调驱动
    tuning.py                  参数低差异序列
    select_model.py            锁定冠军
    evaluate_release.py        终测与连片地形测试
    publish.py                 生成带调参注释的发布源码并同步 local_*.exe
    report.py                  把结果写回策略说明
    standings.py               配对地图统计、错误与耗时汇总
    stress_maps.py             生成连片地形图
    *.inc                      注入源码的特性片段：detours / beam / staging / directional
    decisions.json             93 个挑战版本的晋级记录
    selection.json             锁定记录与已有对战表
    evaluation.json            锁定后的终测结果
  history_plain/               40×40 与四人赛制时代的历史资料，可整体删除
    tooling_40x40/             当时的构建与验证工具（已归档，不参与当前流程）
```

## 各文件用途

### 比赛提交

| 文件 | 说明 |
| --- | --- |
| `code_match.cpp` | 单文件机器人。从 stdin 读 `INIT` / `TURN`，向 stdout 写 `t DIR` 并 flush。内部按文件头的阅读顺序注释，所有可调项标有【可调】或【进阶可调】。 |
| `code_optimized.cpp` | 三行文件：定义 `PAPERBOT_TRAINING_BASELINE` 后包含 `code_match.cpp`，得到只圈地的对照版本。 |

### 规则引擎与对局

| 文件 | 说明 |
| --- | --- |
| `training/game.py` | `Game(cfg, spawns, dirs)` 维护领地、轨迹、保护区；`step()` 按裁判顺序结算两方指令，加速按两个子步处理；`areas()` 返回加权分。`make_start` / `make_terrain` 生成中心对称的出生点与地形。 |
| `training/referee.py` | `Bot(command)` 启动机器人进程；`receive()` 按到达时刻判超时与格式错误，累计到 10 次判负。 |
| `training/engine_matches.py` | `play(seed, seat, args, fixture=None)` 跑完一局并返回一行指标：比分、结果、超时、错误、封口次数、领地内回合、各阶段分差、死亡原因与回合。 |
| `training/train.py` | 命令行：`--candidate` 与 `--baseline` 各给一个可执行文件，`--seeds` 每颗打两局换位，`--map` 指定 41 行地形，`--plain` 关闭地形消息。 |

### 本机 C# 对局路线（Windows，无 g++ 时）

| 文件 | 说明 |
| --- | --- |
| `training/.build/terrain41/port.py` | 把 `code_match.cpp` 或任一模型快照转成 C#。输入 `cpp` 与输出 `cs` 路径，默认转译根目录源码。 |
| `training/.build/terrain41/io.cs` | 转译产物末尾拼接的 C# 通信循环。 |
| `training/.build/terrain41/include/` | 编译期断言用的 `<vector>`、`<string>` 等垫片头文件。 |
| `training/.build/terrain41/check_cpp.py` | 从源码抽出决策部分生成 `terrain_checks.cpp`；加 `--verify` 调用 clang-tidy 做完整源码的语法核验与编译期断言。可用 `--source` 指定别的模型源码。 |
| `training/local_match.exe`、`local_baseline.exe` | 发布版与基线的 C# 程序，供 `train.py` 直接使用。 |

### 训练选型

| 文件 | 说明 |
| --- | --- |
| `training/ladder/benchmark.py` | `init` 固化地图并构建 original / simple；`run <组> <候选> <对手>` 打满 30 局，可断点续跑；`rebuild` 按 `models/*/bot.cpp` 重新生成全部 Windows 程序。 |
| `training/ladder/iterate.py` | `feature(source, name)` 是全部 93 个挑战版本的定义：参数改动、绕墙、逐层扩展、威胁模型等。`run()` 按晋级规则逐个挑战，结果写入 `decisions.json`。被否决的版本只保留记录，不再保留快照。 |
| `training/ladder/refine.py` | 先比较搜索方法，再做四参数联合粗调，然后细调直到连续 24 轮无晋级。 |
| `training/ladder/tuning.py` | 用基数 2/3/5/7 的低差异序列生成参数组合。 |
| `training/ladder/*.inc` | `iterate.py` 注入源码的 C++ 片段：`detours.inc` 绕墙回程、`beam.inc` 逐层扩展、`staging.inc` 换边合评（未采纳）、`directional.inc` 朝向威胁模型（未采纳）。 |
| `training/ladder/select_model.py` | 用已有对局记录建表，冠军取晋级链最后一位，写入 `selection.json`。 |
| `training/ladder/evaluate_release.py` | 调用 `publish.release` 生成发布源码，再在 final 与 stress 两组各对阵原版和上一任冠军，写入 `evaluation.json`。 |
| `training/ladder/publish.py` | `annotated()` 把参数集中到带中文说明的 `struct Settings`，`release()` 构建 `release_<冠军>` 与 `baseline_<冠军>`，覆盖 `code_match.cpp` 并同步 `local_*.exe`。 |
| `training/ladder/report.py` | 把成绩、参数表写回 `圈地策略说明.md`。 |
| `training/ladder/standings.py` | 校验 30 局完整性、按地图配对统计图胜/平/负、汇总错误与耗时。 |
| `training/ladder/stress_maps.py` | 生成带缺口长墙、成片三分地、连续加速格的连片地形图。 |

### 数据与记录

| 文件 | 说明 |
| --- | --- |
| `training/ladder/maps/*.json` | `train` / `confirm` / `final` / `stress` 各 15 张，含种子、出生点、初始方向、41 行地形。`index.json`、`stress-index.json` 存主种子与 SHA-256，加载时校验。 |
| `training/ladder/models/<名字>/` | `bot.cpp` 源码快照、`bot.exe` Windows 程序、`build.json` 源码与程序哈希。保留六个：`original`（训练前的比赛版）、`simple`（原版的纯圈地构建）、`widedetour`（第一任冠军）、`beamfar`（最终冠军）、`release_beamfar`（加注释的发布源码，与 `code_match.cpp` 相同）、`baseline_beamfar`（发布版的纯圈地构建）。 |
| `training/ladder/rounds/<组>__<候选>__<对手>.csv` | 每组 30 局逐局记录；同名 `.json` 记录地图、双方程序的哈希。 |
| `training/ladder/analysis/` | 死亡原因回放：对原版 30 局中 18 次被切、8 次撞头。 |
| `training/ladder/decisions.json` | 每个挑战版本对谁、两组胜负、是否晋级。 |
| `training/ladder/selection.json`、`evaluation.json` | 锁定记录与终测结果。 |
| `training/terrain41_*.csv`、`training/训练报告.md` | 早期 12 局验证，仅作历史参考。 |
| `training/history_plain/` | 40×40 与四人赛制时代的源码、结果与报告。`tooling_40x40/` 是当时的构建工具。当前流程不再引用，可整体删除。 |

## 移植到新环境

### 只参加比赛

复制 `code_match.cpp`，在目标环境编译：

```bash
g++ -std=c++17 -O2 code_match.cpp -o match
```

程序只依赖标准库，不需要其他文件。要求 C++17。若裁判给的可执行文件名或启动方式不同，按平台要求处理即可，入口是 `main`。

接入前核对两件事：

1. 地形消息。程序在 `SPAWN` 行之后、第一个 `TURN` 之前接受可选的 `TERRAIN` 加 41 行地图，字符为 `.`、`3`、`+`、`#`。没有 `TERRAIN` 时按全普通格处理，这意味着它会看不见墙和加速格。正式平台若用别的格式，改 `readTerrain` / `readTurn`。
2. 加速与撞墙的子步顺序。本地约定是进入加速格当回合沿原方向再走一格，两个子步分别结算撞头、切带、封口。若平台规则不同，改 `buildMovement` 与 `simulateLoop`。

### 继续训练（任何有 g++ 的环境）

复制 `code_match.cpp`、`code_optimized.cpp`、`training/game.py`、`referee.py`、`engine_matches.py`、`train.py`、`test_terrain.py`，以及需要的地图 JSON。需要 Python 3.8 以上。

```bash
g++ -std=c++17 -O2 code_match.cpp -o match
g++ -std=c++17 -O2 code_optimized.cpp -o baseline
python -m unittest discover -s training -p test_terrain.py
python training/train.py --candidate ./match --baseline ./baseline --seeds 101 103 --jobs 4 --output duels.csv
```

`--map 地图.txt` 使用自定义的 41 行地形；`--plain` 关闭地形消息。对局输出为 CSV，列含义见 `engine_matches.py` 末尾的 `dict`。`--output` 必须是新文件名。

若想用 `training/ladder/maps/` 里的固化地图做同样的 30 局对照，可直接在 Python 里调用 `engine_matches.play(seed, seat, args, fixture)`，`fixture` 从对应 JSON 读取，`args` 需含 `candidate`、`baseline`、`map=None`、`plain=False`。

### 继续选型（Windows，C# 路线）

本机没有 g++，所以 `benchmark.py` 把 C++ 转译成 C# 后用 .NET Framework 自带的 `csc.exe` 编译。这条路线只在 Windows 上可用，依赖：

- Python 3.8 以上。
- `%SystemRoot%\Microsoft.NET\Framework64\v4.0.30319\csc.exe`。
- 可选：`clang-tidy`，用于 `check_cpp.py --verify`。VS Code 的 C/C++ 扩展自带一份，脚本会自动查找。

```powershell
python training/ladder/benchmark.py rebuild        # 按 models/*/bot.cpp 重建全部程序
python training/ladder/benchmark.py run confirm original simple --jobs 2
python training/.build/terrain41/check_cpp.py --verify
```

`iterate.py` 的 `run(名字列表, 起始冠军)` 会按 `decisions.json` 跳过已评估的名字；新的名字从当前冠军派生。

### 验证清单

移植后依次运行，全部通过再开始对战：

```powershell
python -m unittest discover -s training -p test_terrain.py          # 9 项规则回归
python training/.build/terrain41/check_cpp.py --verify              # 完整源码语法 + 7 项编译期断言
python training/ladder/standings.py final__release_beamfar__original.csv   # 既有记录完整性
```

## 已知限制

- 对局成绩来自 C# 转译版本，C++ 只做了语法与编译期核验。正式二进制的每回合耗时要重新测量；当前 C# 版本最长普通回合 6.6 ms，预算 39 ms。
- 地形协议和子步顺序是本地约定，见上文。
- 所有对手都是同一代码库的变体，没有对第三方 bot 测过。
- 训练地图是随机撒点的单格地形，正式地图分布不同时参数可能漂移。

## 还能继续优化的方向

这些是分析终测记录后明确的切入点，按预期收益排序：

1. **打破僵局。** final-04 对原版的两局，双方各在领地里待了 562/600 回合，只封口 3~5 次，比分 103 比 102。两个保守版本互相把对方吓在家里。可以在双方连续多回合无纸带且没有安全圈时，有条件地放宽暴露期限。
2. **保命走法要看威胁。** 对原版 30 局的 26 次阵亡里 18 次是被切。`fallback()` 只按回家距离选方向，完全不看 `enemyTouch`，计划中断后常常沿最短路撞到对手刀口上。
3. **第一步避开撞头。** 另外 8 次是撞头。走进己方领地的格子不检查对手是否同回合到达，而带着纸带撞头会直接阵亡。
4. **正式地图固定时做地图专属调参。** 出生点每局随机，地形固定。把正式地图放进 `maps/`，生成多组出生点跑同一套 30 局对照，比在随机地图上调参更贴近比赛。
5. **对手多样性。** 补一个随机 bot 和一个贪心 bot 做对手，检查对非同源打法的鲁棒性。

## 本次清理说明

- 删除了 `training/ladder/work/` 的转译中间文件、`__pycache__`、`terrain41/Bot.cs` 默认输出、两个旧 C# 程序，以及 93 个被否决挑战版本的快照。它们都能由 `iterate.py` 的特性定义和 `benchmark.py rebuild` 重新生成；成绩全部保留在 `decisions.json` 与 `rounds/`。
- `training/.build/` 根目录下 40×40 时代的旧工具移入 `history_plain/tooling_40x40/`。
- `benchmark.py` 新增 `rebuild`；记录已完整时不再要求二进制存在或哈希一致，记录不完整时仍严格校验。
