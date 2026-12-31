#include "system.hpp"

#include <dirent.h>
#include <poll.h>
#include <signal.h>
#include <sys/pidfd.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cerrno>
#include <chrono>
#include <filesystem>
#include <set>
#include <tuple>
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

// The number after "Key:" in files like /proc/meminfo, which count in kB unless told otherwise.
std::uint64_t field(std::string_view text, std::string_view key, std::uint64_t unit = 1024) {
    for (auto line : split(text, '\n'))
        if (line.starts_with(key) && line.size() > key.size() && line[key.size()] == ':')
            return integer(words(line.substr(key.size() + 1))[0]) * unit;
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

// Files in /sys that match, such as every fan's speed.
std::vector<std::string> find_files(const std::string& folder, std::string_view entry, std::string_view file) {
    std::vector<std::string> out;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(folder, ec)) {
        if (!e.path().filename().string().starts_with(entry)) continue;
        auto path = e.path() / file;
        if (access(path.c_str(), R_OK) == 0) out.push_back(path);
    }
    return out;
}

double highest(const std::vector<std::string>& files, double otherwise) {
    for (const auto& f : files) otherwise = std::max(otherwise, number(slurp_line(f)));
    return otherwise;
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
        // In millionths of a watt, or of an ampere.
        if (!b.full) b.watts = prefix == "energy" ? rate / 1e6 : rate / 1e6 * value("voltage_now") / 1e6;
        if (rate > 0 && !b.full) b.hours_left = (b.charging ? full - stored : stored) / rate;
        return b;
    }
    return b;
}

void Sampler::read_disk(Snapshot& s, double passed) {
    std::uint64_t read = 0, written = 0, busy = 0;
    for (auto line : split(slurp("/proc/diskstats"), '\n')) {
        const auto f = words(line);
        // Only real hardware, and only whole disks: anything else would count twice.
        if (f.size() < 13 || access(("/sys/block/" + std::string(f[2]) + "/device").c_str(), F_OK) != 0) continue;
        read += integer(f[5]) * 512, written += integer(f[9]) * 512;
        busy = std::max(busy, integer(f[12]));
    }
    if (passed > 0) {
        s.disk_read = read >= read_ ? static_cast<double>(read - read_) / passed : 0;
        s.disk_written = written >= written_ ? static_cast<double>(written - written_) / passed : 0;
        s.disk_busy = busy >= disk_ms_ ? std::min(1.0, static_cast<double>(busy - disk_ms_) / 1000 / passed) : 0;
    }
    read_ = read, written_ = written, disk_ms_ = busy;
}

void Sampler::read_gpu(Snapshot& s, double passed) {
    // AMD says how busy it is. Intel says how long it has slept, which counts
    // everyone, including the desktop, whose own use is not readable.
    static const auto busy = find_files("/sys/class/drm", "card", "device/gpu_busy_percent");
    static const auto asleep = find_files("/sys/class/drm", "card", "gt/gt0/rc6_residency_ms");
    if (!busy.empty()) {
        s.gpu = highest(busy, 0) / 100;
    } else if (!asleep.empty()) {
        const std::uint64_t ms = integer(slurp_line(asleep[0]));
        s.gpu = passed > 0 && ms >= gpu_asleep_ms_
                    ? std::clamp(1 - static_cast<double>(ms - gpu_asleep_ms_) / 1000 / passed, 0.0, 1.0) : 0;
        gpu_asleep_ms_ = ms;
    }
}

// The kernel keeps count of the work done for each opening of the graphics chip.
double Sampler::read_gpu_use(int pid, Known& k, double passed) {
    const std::string dir = "/proc/" + std::to_string(pid);
    // Looking through every open file is slow, so processes take turns.
    const bool look = (round_ + static_cast<unsigned>(pid)) % 5 == 0 || k.round == 0;
    std::vector<std::string> files = k.gpu_files;
    if (look) {
        files.clear();
        if (DIR* fds = opendir((dir + "/fd").c_str())) {
            while (const dirent* e = readdir(fds))
                if (e->d_name[0] != '.' && link_target(dir + "/fd/" + e->d_name).starts_with("/dev/dri/"))
                    files.push_back(dir + "/fdinfo/" + e->d_name);
            closedir(fds);
        }
        k.gpu_files.clear();
    }
    double use = 0;
    for (const auto& file : files) {
        const auto text = slurp(file);
        std::string client;
        std::map<std::string, std::uint64_t, std::less<>> engines, copies;
        for (auto line : split(text, '\n')) {
            const auto colon = line.find(':');
            if (!line.starts_with("drm-") || colon == line.npos) continue;
            const auto key = line.substr(4, colon - 4);
            const auto value = words(line.substr(colon + 1));
            if (value.empty()) continue;
            if (key == "client-id" || key == "pdev") client += std::string(value[0]) + " ";
            else if (key.starts_with("engine-capacity-")) copies[std::string(key.substr(16))] = integer(value[0]);
            else if (key.starts_with("engine-")) engines[std::string(key.substr(7))] = integer(value[0]);
        }
        if (client.empty()) continue;
        // One opening is often shared between files and processes; count it once.
        const auto [it, fresh] = gpu_clients_.try_emplace(client);
        if (it->second.round == round_) continue;
        if (look) k.gpu_files.push_back(file);
        double most = 0;
        for (const auto& [name, ns] : engines) {
            const std::uint64_t before = it->second.engines[name];
            const auto n = copies.find(name);
            const double engine_count = n == copies.end() ? 1 : static_cast<double>(std::max<std::uint64_t>(1, n->second));
            if (!fresh && ns > before) most = std::max(most, static_cast<double>(ns - before) / 1e9 / passed / engine_count);
        }
        it->second = {std::move(engines), round_};
        use += most;
    }
    return std::min(1.0, use);
}

// When a process ends, the kernel adds all it ever read and wrote to its parent.
// What was already shown for it must not show up there a second time.
void Sampler::leave_out_inherited(std::map<std::string, App>& apps) {
    std::unordered_map<int, std::uint64_t> ended;
    for (const auto& [pid, k] : known_) {
        if (k.round == round_ || !k.disk_bytes) continue;
        int heir = k.parent;
        for (int steps = 0; steps < 64; ++steps) {  // the parent may have ended too
            const auto it = known_.find(heir);
            if (it == known_.end() || it->second.round == round_) break;
            heir = it->second.parent;
        }
        ended[heir] += k.disk_bytes;
    }
    for (auto& [name, a] : apps) {
        for (Process& p : a.processes) {
            Known& k = known_[p.pid];
            const auto it = ended.find(p.pid);
            const std::uint64_t now_ended = it == ended.end() ? 0 : it->second;
            const std::uint64_t moved = static_cast<std::uint64_t>(p.disk), known = k.inherited + now_ended;
            p.disk = static_cast<double>(moved - std::min(moved, known));
            // The parent may have been read just before it was told: keep that for one more round.
            k.inherited = std::min(now_ended, known - std::min(moved, known));
        }
    }
}

void Sampler::read_system(Snapshot& s) {
    const double t = now(), passed = system_at_ > 0 ? t - system_at_ : 0;
    system_at_ = t;
    std::size_t i = 0;
    s.cores.clear();
    for (auto line : split(slurp("/proc/stat"), '\n')) {
        if (!line.starts_with("cpu")) break;
        const auto f = words(line);
        Times now_at;
        for (std::size_t k = 1; k < std::min<std::size_t>(f.size(), 9); ++k) {
            now_at.total += integer(f[k]);
            if (k != 4 && k != 5) now_at.busy += integer(f[k]);  // 4 and 5: idle, waiting for disk
        }
        if (cpu_.size() <= i) cpu_.resize(i + 1);
        const Times before = std::exchange(cpu_[i], now_at);
        const double load = now_at.total > before.total && now_at.busy >= before.busy
                                ? static_cast<double>(now_at.busy - before.busy) / static_cast<double>(now_at.total - before.total)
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
    if (passed > 0) {
        s.down = down >= down_ ? static_cast<double>(down - down_) / passed : 0;
        s.up = up >= up_ ? static_cast<double>(up - up_) / passed : 0;
    }
    down_ = down, up_ = up;
    read_disk(s, passed);
    read_gpu(s, passed);

    static const std::string temperature = find_temperature_file();
    static const auto fans = find_files("/sys/class/hwmon", "hwmon", "fan1_input");
    static const auto clocks = find_files("/sys/devices/system/cpu", "cpu", "cpufreq/scaling_cur_freq");
    s.temperature = number(slurp_line(temperature)) / 1000;
    s.fan = highest(fans, -1);
    s.clock = highest(clocks, 0) * 1000;
    s.uptime = number(slurp("/proc/uptime"));
    s.battery = read_battery();
    remember(s.cpu_history, s.cpu);
    remember(s.mem_history, s.mem_total ? static_cast<double>(s.mem_used()) / static_cast<double>(s.mem_total) : 0);
    remember(s.down_history, s.down);
    remember(s.up_history, s.up);
    remember(s.gpu_history, std::max(0.0, s.gpu));
    remember(s.read_history, s.disk_read);
    remember(s.write_history, s.disk_written);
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
        if (statm.size() < 3 || statm[0] == "0") {  // part of the kernel, or just ended
            if (const auto it = known_.find(pid); it != known_.end()) it->second.round = round_;
            continue;
        }
        const Stat stat = read_stat(pid);
        if (!stat.ok) continue;
        const std::uint64_t rss = integer(statm[1]) * page, shared = integer(statm[2]) * page;

        Known& k = known_[pid];
        const bool fresh = k.started != stat.started || k.name != stat.name;
        if (fresh) {
            const bool same = k.started == stat.started;  // it became another program; its counts go on
            const auto counted = same ? std::pair{k.disk_bytes, k.inherited} : std::pair<std::uint64_t, std::uint64_t>{};
            k = {};
            std::tie(k.disk_bytes, k.inherited) = counted;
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
        double gpu = 0, disk = 0;
        if (k.mine) {
            gpu = read_gpu_use(pid, k, passed);
            if (const auto io = slurp(dir + "/io"); !io.empty()) {
                const std::uint64_t bytes = field(io, "read_bytes", 1) + field(io, "write_bytes", 1);
                if (!first && bytes > k.disk_bytes) disk = static_cast<double>(bytes - k.disk_bytes);
                k.disk_bytes = bytes;
            }
        }
        k.round = round_;
        k.parent = stat.parent;

        Process p{.pid = pid, .parent = stat.parent, .started = stat.started, .app = k.app, .name = k.name,
                  .command = k.command, .ram = k.ram, .swap = k.swap,
                  .cpu = first || stat.ticks < k.cpu_ticks
                             ? 0 : static_cast<double>(stat.ticks - k.cpu_ticks) / ticks / passed / cpus,
                  .gpu = gpu, .disk = disk, .age = uptime - static_cast<double>(stat.started) / ticks, .mine = k.mine};
        k.cpu_ticks = stat.ticks;
        App& a = apps[k.app];
        a.name = k.app;
        a.ram += p.ram, a.swap += p.swap, a.cpu += p.cpu;
        a.gpu = std::min(1.0, a.gpu + p.gpu);
        a.processes.push_back(std::move(p));
    }
    closedir(proc);
    leave_out_inherited(apps);
    std::erase_if(known_, [this](const auto& kv) { return kv.second.round != round_; });
    std::erase_if(gpu_clients_, [this](const auto& kv) { return round_ - kv.second.round > 5; });
    std::erase_if(trends_, [&apps](const auto& kv) { return !apps.contains(kv.first); });

    s.apps.clear();
    for (auto& [name, a] : apps) {
        for (Process& p : a.processes) p.disk /= passed, a.disk += p.disk;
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

int force_quit(const std::vector<Process>& targets) {
    std::vector<pollfd> waiting;
    int left = 0;
    for (const auto& p : targets) {
        // Holding on to the process itself, so its number cannot pass to another one.
        const int fd = p.pid > 1 ? pidfd_open(p.pid, 0) : -1;
        if (fd < 0) continue;  // already gone
        const Stat s = read_stat(p.pid);
        if (!s.ok || s.started != p.started) close(fd);
        else if (pidfd_send_signal(fd, SIGKILL, nullptr, 0) != 0 && errno != ESRCH) close(fd), ++left;
        else waiting.push_back({.fd = fd, .events = POLLIN, .revents = 0});
    }
    const double until = now() + 1;
    for (auto& w : waiting) {
        if (poll(&w, 1, std::max(0, static_cast<int>((until - now()) * 1000))) != 1) ++left;
        close(w.fd);
    }
    return left;
}

}  // namespace pc
