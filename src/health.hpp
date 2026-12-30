// Problems that don't announce themselves.
#pragma once

#include <array>
#include <string>
#include <utility>
#include <vector>

namespace pc {

enum class Mark { Ok, Look, Bad, Unknown };

struct Check {
    Mark mark{Mark::Unknown};
    std::string name{}, text{}, advice{};
};

struct HealthReport {
    static constexpr int DAYS = 30;
    std::vector<Check> checks;
    std::array<int, DAYS> installed{}, own{};           // crashes per day, today last
    std::vector<std::pair<std::string, int>> crashing;  // installed programs, most first
};

HealthReport read_health();

}  // namespace pc
