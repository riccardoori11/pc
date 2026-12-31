// What the computer was doing earlier, as written down by `pc watch`.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pc {

struct AppUse {
    std::string name;
    std::uint64_t ram{};
    double cpu{};  // share of the whole computer, 0..1
};

// One minute.
struct Moment {
    std::int64_t when{};  // the end of the minute, unix time
    double cpu{}, memory{};  // 0..1: average and highest
    double battery{-1};      // 0..1, or -1 without a battery
    double watts{}, temperature{};
    bool charging{};
    std::vector<AppUse> apps{};  // only the largest and the busiest
};

struct Warning {
    std::int64_t when{};
    std::string title{}, text{};
};

struct History {
    std::vector<Moment> moments;    // oldest first
    std::vector<Warning> warnings;  // oldest first
};

// One readable file per day, kept for 30 days.
inline constexpr int DAYS_KEPT = 30;
std::string history_folder();

std::string to_line(const Moment& m);
std::string to_line(const Warning& w);
void read_line(std::string_view line, History& into);  // ignores damaged lines

bool save_line(std::int64_t when, const std::string& line);
History read_history(std::int64_t from, std::int64_t to);
void forget_old(std::int64_t now);

}  // namespace pc
