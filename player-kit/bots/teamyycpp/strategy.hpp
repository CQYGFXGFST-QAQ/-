#pragma once
// aaa
#include "bot_sdk.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace teamyy {

constexpr int N = 41;
constexpr int NN = N * N;
constexpr int INF = 1000000000;

// ======================================================================
// 参数区（与 bots/teamyy/params.py 一一对应；调参只动本区块即可）
// ======================================================================
constexpr int MAX_CANDIDATES = 80;
constexpr int MAX_INNER = 30;
struct Rect { int a, b; };
constexpr Rect SIZES[7] = {{4, 6}, {5, 8}, {6, 9}, {5, 7}, {3, 5}, {3, 3}, {2, 2}};
constexpr int STAIRS[2] = {2, 3};
constexpr double P_EW2 = 3.5;
constexpr int P_C0 = 12;
constexpr double P_STICKY = 1.02;
constexpr int P_MARGIN = 0;
constexpr int ESCAPE_BUFFER = 1;
constexpr double P_RISK_PENALTY = 0.35;
constexpr int HUNT_RACE_BUFFER = 2;
constexpr int HUNT_SAFE_BUFFER = 2;
constexpr int P_HUNT_RANGE = 12;
constexpr double P_HUNT_W = 1.0;
constexpr double LEAD_HUNT_W = 0.0;
constexpr double TRAIL_HUNT_W = 2.0;
constexpr int OPENING_TURNS = 50;
constexpr int ENDGAME_TURNS = 50;
constexpr int TAIL_TURNS = 40;
constexpr int OPENING_C0_BONUS = 5;
constexpr int LEAD_MARGIN = 2;
constexpr double LEAD_C0_MULT = 2.0;
constexpr int TRAIL_MARGIN = -1;
constexpr int TRAIL_C0_DIV = 2;
constexpr double TAIL_RATE_MULT = 3.0;
constexpr int STAY_DEPTH = 6;
constexpr int P_GUARD_RADIUS = 6;

inline int DX(char d) { return d == 'L' ? -1 : (d == 'R' ? 1 : 0); }
inline int DY(char d) { return d == 'U' ? -1 : (d == 'D' ? 1 : 0); }
inline char OPP(char d) { return d == 'U' ? 'D' : (d == 'D' ? 'U' : (d == 'L' ? 'R' : 'L')); }
inline const char* DIRS() { return "UDLR"; }

struct Ctx {
    const bot_sdk::GameMap* map = nullptr;
    int seat = 0;
    int turn = 0;
    int max_turns = 0;
    std::array<int8_t, NN> owner{};
    mutable std::array<int8_t, NN> trail{};
    std::array<char, NN> tile{};
    std::array<int8_t, NN> basemap{};

    int val(int k) const { return tile[k] == '*' ? 3 : 1; }
    int idx(int x, int y) const { return y * N + x; }
    bool inb(int x, int y) const { return x >= 0 && y >= 0 && x < N && y < N; }
    int move_steps(int x, int y) const { return map->move_steps(x, y); }
};

class Strategy {
public:
    explicit Strategy(const bot_sdk::InitState& init)
        : init_(init), seat_(init.seat), max_turns_(init.max_turns) {
        const auto& rows = init_.map.terrain();
        for (int k = 0; k < NN; ++k) tile_[k] = rows[k / N][k % N];
        basemap_.fill(-1);
        for (int s = 0; s < 2; ++s) {
            const auto& p = init_.map.calib()[s];
            for (int y = p.y - 1; y <= p.y + 1; ++y)
                for (int x = p.x - 1; x <= p.x + 1; ++x)
                    basemap_[y * N + x] = static_cast<int8_t>(s);
        }
    }

    std::string act(const bot_sdk::TurnState& state) {
        Ctx c;
        c.map = &init_.map;
        c.seat = seat_;
        c.turn = state.turn;
        c.max_turns = max_turns_;
        for (int k = 0; k < NN; ++k) {
            char oc = state.owner[k / N][k % N];
            char tc = state.contour[k / N][k % N];
            c.owner[k] = (oc == '.') ? -1 : static_cast<int8_t>(oc - '0');
            c.trail[k] = (tc == '.') ? -1 : static_cast<int8_t>(tc - '0');
        }
        c.tile = tile_;
        c.basemap = basemap_;

        const auto& me = state.beams[seat_];
        if (!me.alive) {
            plan_.clear();
            return std::string(1, me.dir);
        }
        const int mx = me.x, my = me.y;
        const char mdir = me.dir;

        Facts f = perceive(c, mx, my, mdir, state.beams[1 - seat_]);
        Meta m = meta(c, f);

        char esc = hard_escape(f, m);
        if (esc) {
            plan_.clear();
            return std::string(1, safe_direction(c, esc, mx, my, mdir));
        }

        if (!plan_.empty()) {
            char d = plan_[0];
            if (legal_move(c, d, mx, my, mdir) && (f.home || plan_safe(c, f, m, mx, my)))
                return std::string(1, advance(c, d, mx, my));
            plan_.clear();
        }

        char h = hunt_candidate(f, m, c);
        if (h) {
            plan_.clear();
            return std::string(1, safe_direction(c, h, mx, my, mdir));
        }

        if (f.home && plan_loops(c, f, m, mx, my, mdir)) {
            plan_ = best_plan_;
            last_plan_ = best_plan_;
            return std::string(1, advance(c, plan_[0], mx, my));
        }

        if (!f.home)
            return std::string(1, safe_direction(c, f.home_dir, mx, my, mdir));
        if (f.guard > P_GUARD_RADIUS) {
            char d = explore_dir(c, f, mx, my, mdir);
            if (d) return std::string(1, safe_direction(c, d, mx, my, mdir));
        }
        char d = stay_inside(c, f);
        return std::string(1, safe_direction(c, d, mx, my, mdir));
    }

private:
    struct Facts {
        bool home = false;
        int d_home = INF;
        char home_dir = 0;
        std::array<int, NN> dist{};
        std::array<char, NN> first{};
        std::array<int, NN> reach{};
        int threat = INF;
        int te_home = INF;
        int guard = INF;
        int f0 = 0, e0 = 0, f1 = 0, e1 = 0;
        int diff = 0;
    };

    struct Meta {
        int margin = P_MARGIN;
        double c0 = P_C0;
        double hunt_w = P_HUNT_W;
    };

    struct Route {
        std::vector<char> moves;
        std::vector<int> trail;
    };

    bot_sdk::InitState init_;
    int seat_;
    int max_turns_;
    std::array<char, NN> tile_{};
    std::array<int8_t, NN> basemap_{};
    std::vector<char> plan_;
    std::vector<char> last_plan_;
    std::vector<char> best_plan_;
    std::array<int, NN> queue_{};
    std::array<int, NN> dist2_{};
    std::array<int, NN> home_lb_{};
    std::array<char, NN> mark_{};
    std::array<char, NN> seen_{};

    // ================================================================ 感知
    void bfs_mine(const Ctx& c, int sx, int sy, char first_ban,
                  std::array<int, NN>& dist, std::array<char, NN>& first) {
        dist.fill(-1);
        first.fill(0);
        const int s0 = c.idx(sx, sy);
        dist[s0] = 0;
        int head = 0, tail = 0;
        queue_[tail++] = s0;
        while (head < tail) {
            const int k = queue_[head++];
            const int cx = k % N, cy = k / N;
            for (int i = 0; i < 4; ++i) {
                const char d = DIRS()[i];
                if (k == s0 && d == first_ban) continue;
                const int nx = cx + DX(d), ny = cy + DY(d);
                if (!c.inb(nx, ny)) continue;
                const int nk = c.idx(nx, ny);
                if (dist[nk] >= 0) continue;
                if (c.tile[nk] == '#') continue;
                if (c.trail[nk] == seat_ && nk != s0) continue;
                dist[nk] = dist[k] + 1;
                first[nk] = first[k] ? first[k] : d;
                queue_[tail++] = nk;
            }
        }
    }

    void bfs_plain(const Ctx& c, int sx, int sy, std::array<int, NN>& dist) {
        dist.fill(-1);
        const int s0 = c.idx(sx, sy);
        dist[s0] = 0;
        int head = 0, tail = 0;
        queue_[tail++] = s0;
        while (head < tail) {
            const int k = queue_[head++];
            const int cx = k % N, cy = k / N;
            for (int i = 0; i < 4; ++i) {
                const char d = DIRS()[i];
                const int nx = cx + DX(d), ny = cy + DY(d);
                if (!c.inb(nx, ny)) continue;
                const int nk = c.idx(nx, ny);
                if (dist[nk] >= 0 || c.tile[nk] == '#') continue;
                dist[nk] = dist[k] + 1;
                queue_[tail++] = nk;
            }
        }
    }

    void bfs_blocked(const Ctx& c, int sx, int sy, char first_ban) {
        dist2_.fill(-1);
        const int s0 = c.idx(sx, sy);
        dist2_[s0] = 0;
        int head = 0, tail = 0;
        queue_[tail++] = s0;
        while (head < tail) {
            const int k = queue_[head++];
            const int cx = k % N, cy = k / N;
            for (int i = 0; i < 4; ++i) {
                const char d = DIRS()[i];
                if (k == s0 && d == first_ban) continue;
                const int nx = cx + DX(d), ny = cy + DY(d);
                if (!c.inb(nx, ny)) continue;
                const int nk = c.idx(nx, ny);
                if (dist2_[nk] >= 0 || c.tile[nk] == '#' || mark_[nk]) continue;
                dist2_[nk] = dist2_[k] + 1;
                queue_[tail++] = nk;
            }
        }
    }

    void bfs_sources(const Ctx& c) {
        home_lb_.fill(-1);
        int head = 0, tail = 0;
        for (int k = 0; k < NN; ++k) {
            if (c.owner[k] == seat_) {
                home_lb_[k] = 0;
                queue_[tail++] = k;
            }
        }
        while (head < tail) {
            const int k = queue_[head++];
            const int cx = k % N, cy = k / N;
            for (int i = 0; i < 4; ++i) {
                const char d = DIRS()[i];
                const int nx = cx + DX(d), ny = cy + DY(d);
                if (!c.inb(nx, ny)) continue;
                const int nk = c.idx(nx, ny);
                if (home_lb_[nk] >= 0 || c.tile[nk] == '#') continue;
                home_lb_[nk] = home_lb_[k] + 1;
                queue_[tail++] = nk;
            }
        }
    }

    Facts perceive(const Ctx& c, int mx, int my, char mdir, const bot_sdk::Beam& enemy) {
        Facts f;
        f.home = c.owner[c.idx(mx, my)] == seat_;
        bfs_mine(c, mx, my, OPP(mdir), f.dist, f.first);
        if (!f.home) {
            for (int k = 0; k < NN; ++k) {
                if (c.owner[k] == seat_ && 0 < f.dist[k] && f.dist[k] < f.d_home) {
                    f.d_home = f.dist[k];
                    f.home_dir = f.first[k];
                }
            }
        }

        const int es = enemy.alive ? c.move_steps(enemy.x, enemy.y) : 1;
        const int sp = std::max(1, es);
        int ex, ey, extra;
        if (enemy.alive) {
            ex = enemy.x;
            ey = enemy.y;
            extra = 0;
        } else {
            const auto& cp = init_.map.calib()[enemy.seat];
            ex = cp.x;
            ey = cp.y;
            extra = enemy.restart_in;
        }
        std::array<int, NN> tmp{};
        bfs_plain(c, ex, ey, tmp);
        f.reach.fill(INF);
        for (int k = 0; k < NN; ++k)
            if (tmp[k] >= 0) f.reach[k] = extra + (tmp[k] + sp - 1) / sp;

        for (int k = 0; k < NN; ++k) {
            if (c.trail[k] == seat_ && f.reach[k] < f.threat) f.threat = f.reach[k];
            if (c.owner[k] == 1 - seat_ && 0 < f.reach[k] && f.reach[k] < f.te_home) f.te_home = f.reach[k];
            if (c.owner[k] == seat_ && f.reach[k] < f.guard) f.guard = f.reach[k];
        }

        score_parts(c, f);
        f.diff = (f.f0 - f.e0 / 3) - (f.f1 - f.e1 / 3);
        return f;
    }

    void score_parts(const Ctx& c, Facts& f) {
        f.f0 = f.e0 = f.f1 = f.e1 = 0;
        for (int k = 0; k < NN; ++k) {
            const int o = c.owner[k];
            if (o != 0 && o != 1) continue;
            const int v = c.val(k);
            const int x = k % N, y = k / N;
            int cnt = 0;
            if (y > 0 && c.owner[k - N] == o) ++cnt;
            if (y < N - 1 && c.owner[k + N] == o) ++cnt;
            if (x > 0 && c.owner[k - 1] == o) ++cnt;
            if (x < N - 1 && c.owner[k + 1] == o) ++cnt;
            if (o == 0) {
                f.f0 += v;
                if (c.basemap[k] != 0) f.e0 += 4 - cnt;
            } else {
                f.f1 += v;
                if (c.basemap[k] != 1) f.e1 += 4 - cnt;
            }
        }
    }

    Meta meta(const Ctx& c, const Facts& f) {
        Meta m;
        const int left = c.max_turns - c.turn;
        if (c.turn <= OPENING_TURNS) {
            m.c0 = P_C0 + OPENING_C0_BONUS;
        } else if (left <= ENDGAME_TURNS) {
            if (f.diff >= 0) {
                m.margin = LEAD_MARGIN;
                m.c0 = P_C0 * LEAD_C0_MULT;
                m.hunt_w = LEAD_HUNT_W;
            } else {
                m.margin = TRAIL_MARGIN;
                m.c0 = std::max(5, P_C0 / TRAIL_C0_DIV);
                m.hunt_w = TRAIL_HUNT_W;
            }
        }
        return m;
    }

    // ================================================================ 硬安全
    char hard_escape(const Facts& f, const Meta& m) const {
        if (f.home || f.d_home >= INF) return 0;
        if (f.threat <= f.d_home + m.margin + ESCAPE_BUFFER) return f.home_dir;
        return 0;
    }

    // ================================================================ 承诺续行
    int worst_lack(const Facts& f, const std::vector<int>& trail, int turns, int margin) const {
        int lack = -INF;
        for (int k : trail) {
            const int v = turns + margin - f.reach[k];
            if (v > lack) lack = v;
        }
        return lack;
    }

    bool plan_safe(const Ctx& c, const Facts& f, const Meta& m, int mx, int my) {
        std::vector<int> trail;
        for (int k = 0; k < NN; ++k)
            if (c.trail[k] == seat_) trail.push_back(k);
        const int turns = plan_turns(mx, my, plan_);
        return worst_lack(f, trail, turns, m.margin) < 0;
    }

    // ================================================================ 截杀
    char hunt_candidate(const Facts& f, const Meta& m, const Ctx& c) const {
        if (m.hunt_w <= 0) return 0;
        int best = INF;
        char bd = 0;
        for (int k = 0; k < NN; ++k) {
            if (0 < f.dist[k] && c.trail[k] == 1 - seat_ && f.dist[k] < best) {
                best = f.dist[k];
                bd = f.first[k];
            }
        }
        if (!bd || best > P_HUNT_RANGE) return 0;
        const bool race_ok = best <= f.te_home + HUNT_RACE_BUFFER;
        const bool safe_ok = f.home || f.d_home + HUNT_SAFE_BUFFER < f.threat;
        return (race_ok && safe_ok) ? bd : 0;
    }

    // ================================================================ 闭环候选
    bool plan_loops(const Ctx& c, const Facts& f, const Meta& m, int mx, int my, char mdir) {
        double best_v = -1e18;
        bool has = false;
        Route best;
        int count = 0;
        bfs_sources(c);

        for (int gi = 0; gi < 4 && count <= MAX_CANDIDATES; ++gi) {
            const char d1 = DIRS()[gi];
            if (d1 == OPP(mdir)) continue;
            std::vector<char> in;
            int cx = mx, cy = my;
            while (static_cast<int>(in.size()) < MAX_INNER) {
                const int nx = cx + DX(d1), ny = cy + DY(d1);
                if (!c.inb(nx, ny)) break;
                const int nk = c.idx(nx, ny);
                if (c.owner[nk] != seat_) break;
                cx = nx;
                cy = ny;
                in.push_back(d1);
            }
            for (int d2i = 0; d2i < 2 && count <= MAX_CANDIDATES; ++d2i) {
                const char d2 = (d1 == 'U' || d1 == 'D')
                                    ? (d2i == 0 ? 'L' : 'R')
                                    : (d2i == 0 ? 'U' : 'D');
                for (int si = 0; si < 7 && count <= MAX_CANDIDATES; ++si) {
                    const Rect sz = SIZES[si];
                    for (int vi = 0; vi < 3 && count <= MAX_CANDIDATES; ++vi) {
                        std::vector<char> legs;
                        int slack = sz.a + sz.b + 6;
                        legs.reserve(sz.a + sz.b + 3);
                        for (int i = 0; i < sz.a; ++i) legs.push_back(d1);
                        for (int i = 0; i < sz.b; ++i) legs.push_back(d2);
                        if (vi > 0) {
                            const int c2 = STAIRS[vi - 1];
                            for (int i = 0; i < c2; ++i) legs.push_back(d1);
                            slack = sz.a + sz.b + c2 + 6;
                        }
                        Route r;
                        if (!close_route(c, f, mx, my, in, legs, cx, cy, slack, r)) continue;
                        ++count;
                        if (count > MAX_CANDIDATES) break;
                        if (c.turn + plan_turns(mx, my, r.moves) > c.max_turns) continue;
                        const double v = loop_value(c, f, m, r, mx, my);
                        if (v > best_v) {
                            best_v = v;
                            best = std::move(r);
                            has = true;
                        }
                    }
                }
            }
        }
        if (!has) return false;
        best_plan_ = std::move(best.moves);
        return true;
    }

    bool close_route(const Ctx& c, const Facts& f, int mx, int my,
                     const std::vector<char>& moves, const std::vector<char>& legs,
                     int cx, int cy, int slack, Route& out) {
        std::vector<int> cells;
        if (!trace(c, cx, cy, legs, cells)) return false;
        for (int k : cells)
            if (c.owner[k] == seat_) return false;
        const int ex = cells.back() % N, ey = cells.back() / N;
        if (home_lb_[c.idx(ex, ey)] > slack) return false;

        mark_.fill(0);
        for (int k : cells) mark_[k] = 1;
        bfs_blocked(c, ex, ey, OPP(legs.back()));
        int best_home = INF, bk = -1;
        for (int k = 0; k < NN; ++k) {
            if (c.owner[k] == seat_ && 0 < dist2_[k] && dist2_[k] < best_home) {
                best_home = dist2_[k];
                bk = k;
            }
        }
        if (bk < 0 || best_home > slack) return false;

        std::vector<char> back;
        path_to(c.idx(ex, ey), bk, back);
        if (back.empty() || back[0] == OPP(legs.back())) return false;

        std::vector<char> full = moves;
        full.insert(full.end(), legs.begin(), legs.end());
        full.insert(full.end(), back.begin(), back.end());
        std::vector<int> tr;
        if (!trace(c, mx, my, full, tr)) return false;

        out.moves = std::move(full);
        out.trail.clear();
        for (int k : tr)
            if (c.owner[k] != seat_) out.trail.push_back(k);
        (void)f;
        return true;
    }

    bool trace(const Ctx& c, int sx, int sy, const std::vector<char>& moves, std::vector<int>& cells) {
        cells.clear();
        seen_.fill(0);
        seen_[c.idx(sx, sy)] = 1;
        int x = sx, y = sy;
        for (char d : moves) {
            x += DX(d);
            y += DY(d);
            if (!c.inb(x, y)) return false;
            const int k = c.idx(x, y);
            if (c.tile[k] == '#' || seen_[k]) return false;
            seen_[k] = 1;
            cells.push_back(k);
        }
        return true;
    }

    void path_to(int start, int target, std::vector<char>& out) const {
        out.clear();
        if (dist2_[target] < 0) return;
        int cc = target;
        while (cc != start) {
            const int cx = cc % N, cy = cc / N;
            bool found = false;
            for (int i = 0; i < 4; ++i) {
                const char d = DIRS()[i];
                const int px = cx - DX(d), py = cy - DY(d);
                if (px < 0 || px >= N || py < 0 || py >= N) continue;
                const int pk = py * N + px;
                if (dist2_[pk] == dist2_[cc] - 1 && dist2_[pk] >= 0) {
                    out.push_back(d);
                    cc = pk;
                    found = true;
                    break;
                }
            }
            if (!found) {
                out.clear();
                return;
            }
        }
        std::reverse(out.begin(), out.end());
    }

    int diff_after_fill(const Ctx& c, const Facts& f, const std::vector<int>& got) {
        const int s = seat_;
        mark_.fill(0);
        for (int k : got) mark_[k] = 1;
        long long d_face_me = 0, d_edge_me = 0, d_face_opp = 0, d_edge_opp = 0;
        for (int k : got) {
            const int v = c.val(k);
            d_face_me += v;
            if (c.owner[k] == s) continue;
            const int x = k % N, y = k / N;
            int deg = 0;
            if (y > 0) ++deg;
            if (y < N - 1) ++deg;
            if (x > 0) ++deg;
            if (x < N - 1) ++deg;
            const int voidn = 4 - deg;
            d_edge_me += voidn;
            if (y > 0) {
                const int nk = k - N, no = c.owner[nk];
                if (no != s && !mark_[nk]) d_edge_me += 1;
                if (no == s && c.basemap[nk] != s) d_edge_me -= 1;
            }
            if (y < N - 1) {
                const int nk = k + N, no = c.owner[nk];
                if (no != s && !mark_[nk]) d_edge_me += 1;
                if (no == s && c.basemap[nk] != s) d_edge_me -= 1;
            }
            if (x > 0) {
                const int nk = k - 1, no = c.owner[nk];
                if (no != s && !mark_[nk]) d_edge_me += 1;
                if (no == s && c.basemap[nk] != s) d_edge_me -= 1;
            }
            if (x < N - 1) {
                const int nk = k + 1, no = c.owner[nk];
                if (no != s && !mark_[nk]) d_edge_me += 1;
                if (no == s && c.basemap[nk] != s) d_edge_me -= 1;
            }
            if (c.owner[k] == 1 - s) {
                d_face_opp -= v;
                d_edge_opp -= voidn;
                if (y > 0) {
                    const int nk = k - N, no = c.owner[nk];
                    if (no == 1 - s && !mark_[nk] && c.basemap[nk] != 1 - s) d_edge_opp += 1;
                    if (no != 1 - s) d_edge_opp -= 1;
                }
                if (y < N - 1) {
                    const int nk = k + N, no = c.owner[nk];
                    if (no == 1 - s && !mark_[nk] && c.basemap[nk] != 1 - s) d_edge_opp += 1;
                    if (no != 1 - s) d_edge_opp -= 1;
                }
                if (x > 0) {
                    const int nk = k - 1, no = c.owner[nk];
                    if (no == 1 - s && !mark_[nk] && c.basemap[nk] != 1 - s) d_edge_opp += 1;
                    if (no != 1 - s) d_edge_opp -= 1;
                }
                if (x < N - 1) {
                    const int nk = k + 1, no = c.owner[nk];
                    if (no == 1 - s && !mark_[nk] && c.basemap[nk] != 1 - s) d_edge_opp += 1;
                    if (no != 1 - s) d_edge_opp -= 1;
                }
            }
        }
        const long long me_score = static_cast<long long>(f.f0) + d_face_me - (static_cast<long long>(f.e0) + d_edge_me) / 3;
        const long long op_score = static_cast<long long>(f.f1) + d_face_opp - (static_cast<long long>(f.e1) + d_edge_opp) / 3;
        return static_cast<int>(me_score - op_score);
    }

    void fill_cells(const Ctx& c, int s, std::vector<int>& out) {
        seen_.fill(0);
        int head = 0, tail = 0;
        for (int k = 0; k < NN; ++k) {
            if (c.owner[k] == s || c.trail[k] == s) continue;
            const int x = k % N, y = k / N;
            if (x == 0 || y == 0 || x == N - 1 || y == N - 1) {
                seen_[k] = 1;
                queue_[tail++] = k;
            }
        }
        while (head < tail) {
            const int k = queue_[head++];
            const int cx = k % N, cy = k / N;
            if (cy > 0) {
                const int nk = k - N;
                if (!seen_[nk] && c.owner[nk] != s && c.trail[nk] != s) { seen_[nk] = 1; queue_[tail++] = nk; }
            }
            if (cy < N - 1) {
                const int nk = k + N;
                if (!seen_[nk] && c.owner[nk] != s && c.trail[nk] != s) { seen_[nk] = 1; queue_[tail++] = nk; }
            }
            if (cx > 0) {
                const int nk = k - 1;
                if (!seen_[nk] && c.owner[nk] != s && c.trail[nk] != s) { seen_[nk] = 1; queue_[tail++] = nk; }
            }
            if (cx < N - 1) {
                const int nk = k + 1;
                if (!seen_[nk] && c.owner[nk] != s && c.trail[nk] != s) { seen_[nk] = 1; queue_[tail++] = nk; }
            }
        }
        out.clear();
        for (int k = 0; k < NN; ++k) {
            if (c.owner[k] == s) continue;
            if (c.basemap[k] >= 0) continue;
            if (c.tile[k] == '#') continue;
            if (c.trail[k] == s || !seen_[k]) out.push_back(k);
        }
    }

    void closure_gain(const Ctx& c, int s, const std::vector<int>& cells, int& gain, int& steal,
                      std::vector<int>& got, std::vector<std::pair<int, int8_t>>& saved) {
        saved.clear();
        saved.reserve(cells.size());
        for (int k : cells) {
            saved.emplace_back(k, c.trail[k]);
            c.trail[k] = static_cast<int8_t>(s);
        }
        fill_cells(c, s, got);
        for (const auto& p : saved) c.trail[p.first] = p.second;
        gain = 0;
        steal = 0;
        for (int k : got) {
            if (c.owner[k] == s || c.basemap[k] >= 0) continue;
            const int v = c.val(k);
            gain += v;
            if (c.owner[k] == 1 - s) steal += v;
        }
    }

    double loop_value(const Ctx& c, const Facts& f, const Meta& m, const Route& r, int mx, int my) {
        int gain = 0, steal = 0;
        std::vector<int> got;
        std::vector<std::pair<int, int8_t>> saved;
        closure_gain(c, seat_, r.trail, gain, steal, got, saved);
        if (gain <= 0) return -1e18;
        const int diff = diff_after_fill(c, f, got) - f.diff;
        const int turns = plan_turns(mx, my, r.moves);
        const int lack = worst_lack(f, r.trail, turns, m.margin);
        double rate = (diff + std::max(0.0, P_EW2 - 2.0) * steal) / (turns + m.c0);
        if (lack >= 0) rate -= (lack + 1) * P_RISK_PENALTY;
        if (!last_plan_.empty() && r.moves.size() >= last_plan_.size() &&
            std::equal(last_plan_.begin(), last_plan_.end(), r.moves.begin()))
            rate *= P_STICKY;
        if (c.turn >= c.max_turns - TAIL_TURNS) rate *= TAIL_RATE_MULT;
        return rate;
    }

    int plan_turns(int mx, int my, const std::vector<char>& p) const {
        int turns = 0;
        int i = 0;
        int x = mx, y = my;
        const int n = static_cast<int>(p.size());
        while (i < n) {
            const char d = p[i];
            const int steps = init_.map.move_steps(x, y);
            bool ok = i + steps <= n;
            for (int j = 0; ok && j < steps; ++j)
                if (p[i + j] != d) ok = false;
            if (!ok) {
                turns += 1;
                break;
            }
            i += steps;
            x += DX(d) * steps;
            y += DY(d) * steps;
            turns += 1;
            if (x < 0 || x >= N || y < 0 || y >= N) break;
        }
        return turns;
    }

    bool legal_move(const Ctx& c, char d, int mx, int my, char mdir) const {
        if (d == OPP(mdir)) return false;
        const int steps = c.move_steps(mx, my);
        for (int i = 1; i <= steps; ++i) {
            const int x = mx + i * DX(d), y = my + i * DY(d);
            if (!c.inb(x, y)) return false;
            const int k = c.idx(x, y);
            if (c.tile[k] == '#' || c.trail[k] == seat_) return false;
        }
        return true;
    }

    char safe_direction(const Ctx& c, char preferred, int mx, int my, char mdir) const {
        if (preferred && legal_move(c, preferred, mx, my, mdir)) return preferred;
        for (int i = 0; i < 4; ++i) {
            const char d = DIRS()[i];
            if (d == preferred) continue;
            if (legal_move(c, d, mx, my, mdir)) return d;
        }
        return mdir;
    }

    char advance(const Ctx& c, char d, int mx, int my) {
        const int steps = c.move_steps(mx, my);
        bool ok = static_cast<int>(plan_.size()) >= steps;
        for (int i = 0; ok && i < steps; ++i)
            if (plan_[i] != d) ok = false;
        if (ok) {
            plan_.erase(plan_.begin(), plan_.begin() + steps);
        } else {
            plan_.clear();
        }
        return d;
    }

    char explore_dir(const Ctx& c, const Facts& f, int mx, int my, char mdir) const {
        int best = -1;
        char bd = 0;
        for (int i = 0; i < 4; ++i) {
            const char d = DIRS()[i];
            if (d == OPP(mdir) || !legal_move(c, d, mx, my, mdir)) continue;
            const int steps = c.move_steps(mx, my);
            const int x = mx + steps * DX(d), y = my + steps * DY(d);
            const int k = c.idx(x, y);
            const int v = f.reach[k] + (c.owner[k] != seat_ ? 50 : 0);
            if (v > best) {
                best = v;
                bd = d;
            }
        }
        return bd;
    }

    char stay_inside(const Ctx& c, const Facts& f) const {
        int best = -1;
        int bk = -1;
        for (int k = 0; k < NN; ++k) {
            if (c.owner[k] == seat_ && 0 < f.dist[k] && f.dist[k] <= STAY_DEPTH && f.reach[k] > best) {
                best = f.reach[k];
                bk = k;
            }
        }
        if (bk < 0) {
            for (int k = 0; k < NN; ++k) {
                if (c.owner[k] == seat_ && 0 < f.dist[k] && f.reach[k] > best) {
                    best = f.reach[k];
                    bk = k;
                }
            }
        }
        return bk < 0 ? 0 : f.first[bk];
    }
};

}  // namespace teamyy

using teamyy::Strategy;
