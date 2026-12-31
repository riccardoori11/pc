// `pc watch`: runs in the background, writes down each minute and warns about trouble.
#pragma once

#include <map>
#include <string>
#include <vector>

#include "history.hpp"
#include "system.hpp"

namespace pc {

// Decides when something is worth a warning. Times are seconds on any steady clock.
class Watcher {
public:
    static bool trouble(const Snapshot& s);  // worth a closer look at the apps
    std::vector<Warning> look(const Snapshot& s, double t);
    std::vector<Warning> look_at_minute(const Moment& m, bool on_battery, double hours_left, double t);

private:
    struct State { double since{-1}, quiet_until{}; };
    bool due(const std::string& what, bool wrong, double hold, double t);
    std::map<std::string, State> states_;
};

// Gathers readings into one Moment.
class Minute {
public:
    void add(const Snapshot& s);
    void add_apps(const Snapshot& s, double seconds);
    Moment finish(std::int64_t when);

private:
    struct Use { std::uint64_t ram{}; double busy{}; };
    Moment m_;
    int readings_{};
    double cpu_{}, watts_{}, seconds_{};
    std::map<std::string, Use> apps_;
};

bool is_watching();
int watch_run();     // what the background service runs
int watch_status();
int watch_on();
int watch_off();

}  // namespace pc
