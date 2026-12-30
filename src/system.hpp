// Live readings: processor, memory, network, battery and running apps.
#pragma once

#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace pc {

struct Process {
    int pid{}, parent{};
    std::uint64_t started{};  // together with pid, identifies a process for good
    std::string app, name, command;
    std::uint64_t ram{}, swap{};
    double cpu{};  // share of the whole computer, 0..1
    double age{};
    bool mine{};
};

struct App {
    std::string name;
    std::uint64_t ram{}, swap{};
    double cpu{};
    std::int64_t change{};  // memory gained since pc started
    std::vector<double> cpu_history;
    std::vector<Process> processes;
};

struct Battery {
    bool present{}, charging{}, full{};
    double level{}, health{};  // 0..1; health compares with when it was new
    double hours_left{};       // 0: not known
    int cycles{}, limit{};
};

struct Snapshot {
    double cpu{}, temperature{}, uptime{};
    std::vector<double> cores;
    std::uint64_t mem_total{}, mem_available{}, mem_free{}, swap_total{}, swap_used{};
    double down{}, up{};  // bytes per second
    Battery battery;
    std::vector<App> apps;  // most memory first
    std::deque<double> cpu_history, mem_history, down_history, up_history;

    std::uint64_t mem_used() const { return mem_total - mem_available; }
};

inline constexpr const char* SYSTEM_APP = "system services";

Battery read_battery();

class Sampler {
public:
    void read_system(Snapshot& s);  // cheap, call often
    void read_apps(Snapshot& s);    // looks at every process

private:
    struct Times { std::uint64_t busy{}, total{}; };
    struct Known {
        std::uint64_t started{}, cpu_ticks{}, rss_when_read{}, ram{}, swap{};
        double read_at{-1e9};
        std::string app, name, command;
        bool mine{};
        unsigned round{};
    };
    struct Trend {
        std::uint64_t first{};
        std::deque<double> cpu;
    };
    std::vector<Times> cpu_;
    double net_at_{}, apps_at_{};
    std::uint64_t down_{}, up_{};
    unsigned round_{};
    std::unordered_map<int, Known> known_;
    std::map<std::string, Trend> trends_;
};

// Politely asks processes to close (SIGTERM). Returns how many were asked.
int ask_to_quit(const std::vector<Process>& targets);
// Why these must not be closed from here, or empty if they may be.
std::string protected_reason(const std::vector<Process>& processes);
// The processes that started the others: asking these lets an app shut down cleanly.
std::vector<Process> top_processes(const App& app);

}  // namespace pc
