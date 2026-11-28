#include "bot.hpp"
#include "arena.hpp"
constexpr auto outcome = report(match(WIDTH, HEIGHT, LAYOUT, SIDE_ID, SEED, TURNS, TRIALS, VARIANT), VARIANT);
template<unsigned long long ScoreValue> struct MatchReport;
MatchReport<outcome> show;

