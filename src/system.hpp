// Live readings: processor, memory, graphics, disk, network, battery and running apps.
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
    double gpu{};  // share of the graphics chip, 0..1
    double disk{};  // bytes read and written per second
    double age{};
    bool mine{};
};

struct App {
    std::string name;
    std::uint64_t ram{}, swap{};
    double cpu{}, gpu{}, disk{};
    std::int64_t change{};  // memory gained since pc started
    std::vector<double> cpu_history;
    std::vector<Process> processes;
};

struct Battery {
    bool present{}, charging{}, full{};
    double level{}, health{};  // 0..1; health compares with when it was new
    double hours_left{};       // 0: not known
    double watts{};            // going in or out
    int cycles{}, limit{};
};

struct Snapshot {
    double cpu{}, temperature{}, uptime{};
    double clock{};    // of the fastest core, in Hz
    double fan{-1};    // turns per minute; -1: no fan to read
    double gpu{-1};    // 0..1; -1: this graphics chip does not say
    std::vector<double> cores;
    std::uint64_t mem_total{}, mem_available{}, mem_free{}, swap_total{}, swap_used{};
    double down{}, up{};  // bytes per second
    double disk_read{}, disk_written{}, disk_busy{};  // bytes per second, and 0..1
    Battery battery;
    std::vector<App> apps;  // most memory first
    std::deque<double> cpu_history, mem_history, down_history, up_history, gpu_history, read_history, write_history;

    std::uint64_t mem_used() const { return mem_total - mem_available; }
};

// Processes that keep their details to themselves. What they do with the disk and
// the graphics chip cannot be read either.
inline constexpr const char* SYSTEM_APP = "system services";

Battery read_battery();

class Sampler {
public:
    void read_system(Snapshot& s);  // cheap, call often
    void read_apps(Snapshot& s);    // looks at every process

private:
    struct Times { std::uint64_t busy{}, total{}; };
    struct Known {
        std::uint64_t started{}, cpu_ticks{}, rss_when_read{}, ram{}, swap{}, disk_bytes{}, inherited{};
        int parent{};
        std::vector<std::string> gpu_files;  // one for each time it opened the graphics chip
        double read_at{-1e9};
        std::string app, name, command;
        bool mine{};
        unsigned round{};
    };
    struct Trend {
        std::uint64_t first{};
        std::deque<double> cpu;
    };
    struct GpuClient {
        std::map<std::string, std::uint64_t, std::less<>> engines;  // nanoseconds of work so far
        unsigned round{};
    };
    void read_disk(Snapshot& s, double passed);
    void read_gpu(Snapshot& s, double passed);
    double read_gpu_use(int pid, Known& k, double passed);
    void leave_out_inherited(std::map<std::string, App>& apps);

    std::vector<Times> cpu_;
    double system_at_{}, apps_at_{};
    std::uint64_t down_{}, up_{}, read_{}, written_{}, disk_ms_{}, gpu_asleep_ms_{};
    std::map<std::string, GpuClient> gpu_clients_;
    unsigned round_{};
    std::unordered_map<int, Known> known_;
    std::map<std::string, Trend> trends_;
};

// Politely asks processes to close (SIGTERM). Returns how many were asked.
int ask_to_quit(const std::vector<Process>& targets);
// Stops processes at once (SIGKILL) and waits a moment. Returns how many are still there.
int force_quit(const std::vector<Process>& targets);
// Why these must not be closed from here, or empty if they may be.
std::string protected_reason(const std::vector<Process>& processes);
// The processes that started the others: asking these lets an app shut down cleanly.
std::vector<Process> top_processes(const App& app);

}  // namespace pc
