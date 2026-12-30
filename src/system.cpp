#include "system.hpp"

#include <dirent.h>
#include <signal.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <set>
#include <utility>

#include "base.hpp"

namespace fs = std::filesystem;

namespace pc {

namespace {

double now() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::uint64_t integer(std::string_view s) {
    std::uint64_t v = 0;
    std::from_chars(s.data(), s.data() + s.size(), v);
    return v;
}

// The number after "Key:" in files like /proc/meminfo, in bytes.
std::uint64_t field(std::string_view text, std::string_view key) {
    for (auto line : split(text, '\n'))
        if (line.starts_with(key) && line.size() > key.size() && line[key.size()] == ':')
            return integer(words(line.substr(key.size() + 1))[0]) * 1024;
    return 0;
}

void remember(std::deque<double>& history, double v) {
    history.push_back(v);
    if (history.size() > 400) history.pop_front();
}

std::string find_temperature_file() {
    std::error_code ec;
    for (const auto& e : fs::directory_iterator("/sys/class/hwmon", ec)) {
        auto name = slurp_line(e.path() / "name");
        if (name == "coretemp" || name == "k10temp" || name == "zenpower") return e.path() / "temp1_input";
    }
    return "/sys/class/thermal/thermal_zone0/temp";
}

struct Stat {
    std::string name;
    int parent{};
    std::uint64_t ticks{}, started{};
    bool ok{};
};

Stat read_stat(int pid) {
    Stat s;
    const auto text = slurp("/proc/" + std::to_string(pid) + "/stat");
    // The name sits in brackets and may itself contain spaces or brackets.
    const auto open = text.find('('), close = text.rfind(')');
    if (open == text.npos || close == text.npos) return s;
    const auto rest = words(std::string_view(text).substr(close + 1));
    if (rest.size() < 20) return s;
    s.name = text.substr(open + 1, close - open - 1);
    s.parent = static_cast<int>(integer(rest[1]));
    s.ticks = integer(rest[11]) + integer(rest[12]);
    s.started = integer(rest[19]);
    s.ok = true;
    return s;
}

std::string link_target(const std::string& path) {
    char buf[4096];
    ssize_t n = readlink(path.c_str(), buf, sizeof buf);
    return n > 0 ? std::string(buf, static_cast<std::size_t>(n)) : std::string();
}

std::string app_name(std::string exe, const std::string& name, const std::vector<std::string_view>& args) {
    if (exe.ends_with(" (deleted)")) exe.resize(exe.size() - 10);
    std::string base = exe.substr(exe.rfind('/') + 1);
    if (base.empty()) return name;
    // Name a script after itself, not after python.
    static const std::set<std::string, std::less<>> interpreters{"node", "bash", "sh", "perl", "ruby", "java"};
    if (interpreters.contains(base) || base.starts_with("python")) {
        for (std::size_t i = 1; i < args.size(); ++i) {
            if (args[i].starts_with('-')) continue;
            if (args[i].find_first_of("/.") != args[i].npos && args[i].find(' ') == args[i].npos)
                return base + ": " + std::string(args[i].substr(args[i].rfind('/') + 1));
            break;
        }
        return base;
    }
    // Some programs live in a file named after their version, like ".../claude/2.1.358".
    if (base.find('.') != base.npos && base.find_first_not_of("0123456789.") == base.npos) return name;
    return base;
}

}  // namespace

Battery read_battery() {
    Battery b;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator("/sys/class/power_supply", ec)) {
        auto value = [&e](const char* f) { return number(slurp_line(e.path() / f)); };
        const char* kind = value("energy_full") > 0 ? "energy" : "charge";
        const std::string prefix = kind;
        const double full = value((prefix + "_full").c_str()), design = value((prefix + "_full_design").c_str());
        if (full <= 0 || design <= 0) continue;
        b.present = true;
        b.level = value("capacity") / 100;
        b.health = full / design;
        b.cycles = static_cast<int>(value("cycle_count"));
        b.limit = static_cast<int>(value("charge_control_end_threshold"));
        const auto status = slurp_line(e.path() / "status");
        b.charging = status == "Charging";
        b.full = !b.charging && status != "Discharging";
        const double rate = value(prefix == "energy" ? "power_now" : "current_now");
        const double stored = value((prefix + "_now").c_str());
        if (rate > 0 && !b.full) b.hours_left = (b.charging ? full - stored : stored) / rate;
        return b;
    }
    return b;
}

void Sampler::read_system(Snapshot& s) {
    std::size_t i = 0;
    s.cores.clear();
    for (auto line : split(slurp("/proc/stat"), '\n')) {
        if (!line.starts_with("cpu")) break;
        const auto f = words(line);
        Times t;
        for (std::size_t k = 1; k < std::min<std::size_t>(f.size(), 9); ++k) {
            t.total += integer(f[k]);
            if (k != 4 && k != 5) t.busy += integer(f[k]);  // 4 and 5: idle, waiting for disk
        }
        if (cpu_.size() <= i) cpu_.resize(i + 1);
        const Times before = std::exchange(cpu_[i], t);
        const double load = t.total > before.total && t.busy >= before.busy
                                ? static_cast<double>(t.busy - before.busy) / static_cast<double>(t.total - before.total)
                                : 0;
        if (i++ == 0) s.cpu = load;
        else s.cores.push_back(load);
    }

    const auto mem = slurp("/proc/meminfo");
    s.mem_total = field(mem, "MemTotal");
    s.mem_available = field(mem, "MemAvailable");
    s.mem_free = field(mem, "MemFree");
    s.swap_total = field(mem, "SwapTotal");
    s.swap_used = s.swap_total - field(mem, "SwapFree");

    std::uint64_t down = 0, up = 0;
    for (auto line : split(slurp("/proc/net/dev"), '\n')) {
        const auto colon = line.find(':');
        if (colon == line.npos) continue;
        const auto name = words(line.substr(0, colon));
        const auto f = words(line.substr(colon + 1));
        // Only real hardware: container and VPN interfaces would count traffic twice.
        if (name.empty() || f.size() < 9 ||
            access(("/sys/class/net/" + std::string(name[0]) + "/device").c_str(), F_OK) != 0) continue;
        down += integer(f[0]);
        up += integer(f[8]);
    }
    const double t = now(), passed = t - net_at_;
    if (net_at_ > 0 && passed > 0) {
        s.down = down >= down_ ? static_cast<double>(down - down_) / passed : 0;
        s.up = up >= up_ ? static_cast<double>(up - up_) / passed : 0;
    }
    down_ = down, up_ = up, net_at_ = t;

    static const std::string temperature = find_temperature_file();
    s.temperature = number(slurp_line(temperature)) / 1000;
    s.uptime = number(slurp("/proc/uptime"));
    s.battery = read_battery();
    remember(s.cpu_history, s.cpu);
    remember(s.mem_history, s.mem_total ? static_cast<double>(s.mem_used()) / static_cast<double>(s.mem_total) : 0);
    remember(s.down_history, s.down);
    remember(s.up_history, s.up);
}

void Sampler::read_apps(Snapshot& s) {
    static const double ticks = static_cast<double>(sysconf(_SC_CLK_TCK));
    static const auto page = static_cast<std::uint64_t>(sysconf(_SC_PAGESIZE));
    static const double cpus = static_cast<double>(sysconf(_SC_NPROCESSORS_ONLN));
    const double t = now(), passed = t - apps_at_, uptime = number(slurp("/proc/uptime"));
    const bool first = apps_at_ == 0;
    apps_at_ = t;
    ++round_;

    std::map<std::string, App> apps;
    DIR* proc = opendir("/proc");
    if (!proc) return;
    while (const dirent* e = readdir(proc)) {
        const int pid = static_cast<int>(number(e->d_name));
        if (pid <= 0) continue;
        const std::string dir = "/proc/" + std::string(e->d_name);
        const auto statm_text = slurp(dir + "/statm");
        const auto statm = words(statm_text);
        if (statm.size() < 3 || statm[0] == "0") continue;  // part of the kernel, or just ended
        const Stat stat = read_stat(pid);
        if (!stat.ok) continue;
        const std::uint64_t rss = integer(statm[1]) * page, shared = integer(statm[2]) * page;

        Known& k = known_[pid];
        const bool fresh = k.started != stat.started || k.name != stat.name;
        if (fresh) {
            k = {};
            k.started = stat.started;
            k.cpu_ticks = stat.ticks;
            k.name = stat.name;
            const auto raw = slurp(dir + "/cmdline");
            const auto args = split(raw, '\0');
            for (auto a : args) k.command += (k.command.empty() ? "" : " ") + std::string(a);
            k.app = app_name(link_target(dir + "/exe"), stat.name, args);
        }
        // Exact memory use is slow to read, so only ask again when it has moved.
        const std::uint64_t moved = rss > k.rss_when_read ? rss - k.rss_when_read : k.rss_when_read - rss;
        if (moved > std::max<std::uint64_t>(1 << 20, rss / 50) || t - k.read_at > 30) {
            const auto exact = slurp(dir + "/smaps_rollup");
            k.mine = !exact.empty();
            if (k.mine) {
                // Pss splits memory shared between processes fairly, so totals add up.
                k.ram = field(exact, "Pss");
                k.swap = field(exact, "SwapPss");
            } else {
                k.app = SYSTEM_APP;
                k.ram = rss - std::min(rss, shared);
            }
            k.rss_when_read = rss;
            k.read_at = t;
        }
        k.round = round_;

        Process p{.pid = pid, .parent = stat.parent, .started = stat.started, .app = k.app, .name = k.name,
                  .command = k.command, .ram = k.ram, .swap = k.swap,
                  .cpu = first || stat.ticks < k.cpu_ticks
                             ? 0 : static_cast<double>(stat.ticks - k.cpu_ticks) / ticks / passed / cpus,
                  .age = uptime - static_cast<double>(stat.started) / ticks, .mine = k.mine};
        k.cpu_ticks = stat.ticks;
        App& a = apps[k.app];
        a.name = k.app;
        a.ram += p.ram, a.swap += p.swap, a.cpu += p.cpu;
        a.processes.push_back(std::move(p));
    }
    closedir(proc);
    std::erase_if(known_, [this](const auto& kv) { return kv.second.round != round_; });
    std::erase_if(trends_, [&apps](const auto& kv) { return !apps.contains(kv.first); });

    s.apps.clear();
    for (auto& [name, a] : apps) {
        const std::uint64_t size = a.ram + a.swap;
        Trend& trend = trends_.try_emplace(name, Trend{size, {}}).first->second;
        trend.cpu.push_back(a.cpu);
        if (trend.cpu.size() > 12) trend.cpu.pop_front();
        a.change = static_cast<std::int64_t>(size) - static_cast<std::int64_t>(trend.first);
        a.cpu_history.assign(trend.cpu.begin(), trend.cpu.end());
        std::ranges::sort(a.processes, std::greater{}, [](const Process& p) { return p.ram + p.swap; });
        s.apps.push_back(std::move(a));
    }
    std::ranges::sort(s.apps, std::greater{}, [](const App& a) { return a.ram + a.swap; });
}

std::vector<Process> top_processes(const App& app) {
    std::set<int> pids;
    for (const auto& p : app.processes) pids.insert(p.pid);
    std::vector<Process> out;
    for (const auto& p : app.processes)
        if (!pids.contains(p.parent)) out.push_back(p);
    return out;
}

std::string protected_reason(const std::vector<Process>& processes) {
    std::set<int> pids;
    for (const auto& p : processes) {
        if (!p.mine) return "it belongs to the system";
        // systemd keeps apps apart from what the desktop itself needs, such as
        // KWin and the sound server. Anything not clearly an app is left alone.
        const auto group = slurp("/proc/" + std::to_string(p.pid) + "/cgroup");
        if (!group.empty() && !group.contains("/app.slice/") && !group.contains("/background.slice/"))
            return "your desktop session depends on it";
        pids.insert(p.pid);
    }
    // The terminal, shell or tmux that pc itself is running in.
    for (int pid = getpid(); pid > 1; pid = read_stat(pid).parent)
        if (pids.contains(pid)) return "pc is running inside it";
    return {};
}

int ask_to_quit(const std::vector<Process>& targets) {
    int asked = 0;
    for (const auto& p : targets) {
        // The number may have been reused for something else since it was listed.
        const Stat s = read_stat(p.pid);
        if (p.pid > 1 && s.ok && s.started == p.started && kill(p.pid, SIGTERM) == 0) ++asked;
    }
    return asked;
}

}  // namespace pc
