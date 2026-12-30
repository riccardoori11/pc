// Git projects: what is not backed up, and how active you have been.
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace pc {

struct Repo {
    std::string path{}, branch{};
    std::int64_t last{};  // time of the newest commit, 0 if there is none
    int risk{};           // 0 fine .. 4 exists nowhere else
    std::vector<std::string> problems{};
    std::vector<std::string> changed{};   // "M file"
    std::vector<std::string> unpushed{};  // commit titles
    std::vector<double> weeks{};          // your commits per week, oldest first
};

struct RepoReport {
    std::vector<Repo> repos;         // riskiest first
    std::map<std::int64_t, int> days;  // your commits per day, see day_number()
    int at_risk{}, commits{};
    int this_week{}, this_month{}, streak{}, longest_streak{};  // streaks count days in a row
};

std::int64_t day_number(std::int64_t unix_time);  // local days since 1970

// Read-only and offline: "not pushed" compares with your last push or fetch.
RepoReport read_repos();

}  // namespace pc
