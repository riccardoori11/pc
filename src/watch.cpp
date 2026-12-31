#include "watch.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <format>
#include <fstream>
#include <print>
#include <set>
#include <thread>
#include <utility>

#include "base.hpp"
#include "repos.hpp"

namespace fs = std::filesystem;

namespace pc {

namespace {

constexpr double FULL = 0.9;  // the tmux line turns red here too
constexpr double HOT = 95;
constexpr double BUSY = 0.1;  // one stuck program fills one of 8 cores, which is 0.125
constexpr const char* SERVICE = "pc-watch.service";

double steady() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

double memory_of(const Snapshot& s) {
    return s.mem_total ? static_cast<double>(s.mem_used()) / static_cast<double>(s.mem_total) : 0;
}

std::string escaped(const std::string& s) {  // notifications understand a little HTML
    std::string out;
    for (char c : s) out += c == '&' ? "&amp;" : c == '<' ? "&lt;" : c == '>' ? "&gt;" : std::string(1, c);
    return out;
}

void notify(const Warning& w) {
    run({"notify-send", "--app-name=pc", "--icon=utilities-system-monitor", "--", w.title, escaped(w.text)}, 5000);
}

// Only one may record at a time. The lock goes away with the process.
int take_lock() {
    const int fd = open((history_folder() + "/lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) == 0) return fd;
    if (fd >= 0) close(fd);
    return -1;
}

std::string service_file() {
    const char* config = std::getenv("XDG_CONFIG_HOME");
    return (config && *config == '/' ? std::string(config) : home() + "/.config") + "/systemd/user/" + SERVICE;
}

bool systemctl(std::vector<std::string> args) {
    args.insert(args.begin(), {"systemctl", "--user"});
    auto r = run(args, 30000, true);
    r.out.erase(r.out.find_last_not_of('\n') + 1);
    if (r.code != 0) std::println(stderr, "pc watch: {} did not work: {}", args[2], r.code < 0 ? "it could not start, or took too long" : r.out);
    return r.code == 0;
}

}  // namespace

bool Watcher::due(const std::string& what, bool wrong, double hold, double t) {
    State& s = states_[what];
    if (!wrong) {
        s.since = -1;
        return false;
    }
    if (s.since < 0) s.since = t;
    if (t - s.since < hold || t < s.quiet_until) return false;
    s.quiet_until = t + 3600;  // the same thing at most once an hour
    return true;
}

bool Watcher::trouble(const Snapshot& s) { return memory_of(s) >= FULL || s.temperature >= HOT; }

std::vector<Warning> Watcher::look(const Snapshot& s, double t) {
    std::vector<Warning> out;
    const App *largest = nullptr, *busiest = nullptr;
    for (const App& a : s.apps) {
        if (a.name == SYSTEM_APP) continue;
        if (!largest || a.ram + a.swap > largest->ram + largest->swap) largest = &a;
        if (!busiest || a.cpu > busiest->cpu) busiest = &a;
    }
    if (due("memory", memory_of(s) >= FULL, 30, t))
        out.push_back({.title = "Memory is almost full",
                       .text = std::format("{} left.{}", human(static_cast<double>(s.mem_available)),
                                           largest ? std::format(" {} uses the most: {}.", largest->name, human(static_cast<double>(largest->ram + largest->swap))) : "")});
    if (due("heat", s.temperature >= HOT, 60, t))
        out.push_back({.title = std::format("The processor is at {:.0f}°C", s.temperature),
                       .text = busiest && busiest->cpu >= 0.05 ? std::format("{} is the busiest, using {:.0f}% of it.", busiest->name, busiest->cpu * 100)
                                                               : "Nothing is very busy, so check that air can get out."});
    return out;
}

std::vector<Warning> Watcher::look_at_minute(const Moment& m, bool on_battery, double hours_left, double t) {
    std::vector<Warning> out;
    std::set<std::string> busy;
    for (const auto& a : m.apps)
        if (on_battery && a.cpu >= BUSY) busy.insert("busy " + a.name);
    for (auto& [what, state] : states_)
        if (what.starts_with("busy ") && !busy.contains(what)) state.since = -1;
    for (const auto& a : m.apps) {
        // Counted from the end of the first minute, so this is the tenth.
        if (!busy.contains("busy " + a.name) || !due("busy " + a.name, true, 9 * 60 - 5, t)) continue;
        out.push_back({.when = m.when, .title = std::format("{} is using up the battery", a.name),
                       .text = std::format("It has kept the processor busy for 10 minutes, {:.0f}% in the last one.{}", a.cpu * 100,
                                           hours_left > 0 ? std::format(" About {} left.", human_age(hours_left * 3600)) : "")});
    }
    return out;
}

void Minute::add(const Snapshot& s) {
    ++readings_;
    cpu_ += s.cpu, watts_ += s.battery.watts;
    m_.memory = std::max(m_.memory, memory_of(s));
    m_.temperature = std::max(m_.temperature, s.temperature);
    m_.battery = s.battery.present ? s.battery.level : -1;
    m_.charging = s.battery.charging;
}

void Minute::add_apps(const Snapshot& s, double seconds) {
    seconds_ += seconds;
    for (const App& a : s.apps) {
        Use& u = apps_[a.name];
        u.ram = std::max(u.ram, a.ram + a.swap);
        u.busy += a.cpu * seconds;
    }
}

Moment Minute::finish(std::int64_t when) {
    m_.when = when;
    m_.cpu = std::clamp(cpu_ / std::max(1, readings_), 0.0, 1.0);
    m_.watts = watts_ / std::max(1, readings_);
    std::vector<AppUse> all;
    for (const auto& [name, u] : apps_) all.push_back({name, u.ram, std::clamp(u.busy / std::max(1.0, seconds_), 0.0, 1.0)});
    std::ranges::stable_sort(all, std::greater{}, &AppUse::cpu);
    const auto busy = std::min<std::ptrdiff_t>(4, std::ranges::count_if(all, [](const AppUse& a) { return a.cpu >= 0.005; }));
    std::ranges::stable_sort(all.begin() + busy, all.end(), std::greater{}, &AppUse::ram);
    all.resize(std::min<std::size_t>(all.size(), static_cast<std::size_t>(busy) + 5));
    std::ranges::stable_sort(all, std::greater{}, &AppUse::ram);
    m_.apps = std::move(all);
    return std::exchange(*this, Minute{}).m_;
}

bool is_watching() {
    const int fd = open((history_folder() + "/lock").c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    const bool taken = flock(fd, LOCK_SH | LOCK_NB) != 0;
    close(fd);
    return taken;
}

int watch_run() {
    using namespace std::chrono_literals;
    // Starts a new line too, in case the last one was cut short.
    if (!save_line(std::time(nullptr), "\n")) {
        std::println(stderr, "pc watch: cannot write to {}", tilde(history_folder()));
        return 1;
    }
    if (take_lock() < 0) {
        std::println(stderr, "pc watch: already running");
        return 1;
    }
    Sampler sampler;
    Snapshot s;
    Watcher watcher;
    Minute minute;
    sampler.read_system(s);
    sampler.read_apps(s);
    double apps_at = steady();
    std::int64_t today = 0;
    const auto tell = [](std::vector<Warning> warnings) {
        for (Warning& w : warnings) {
            w.when = std::time(nullptr);
            save_line(w.when, to_line(w));
            notify(w);
        }
    };
    for (int tick = 1;; ++tick) {
        std::this_thread::sleep_for(10s);
        sampler.read_system(s);
        minute.add(s);
        const bool whole = tick % 6 == 0;
        if (whole || Watcher::trouble(s)) {
            sampler.read_apps(s);
            const double t = steady();
            minute.add_apps(s, t - apps_at);
            apps_at = t;
        }
        tell(watcher.look(s, steady()));
        if (!whole) continue;
        const Moment m = minute.finish(std::time(nullptr));
        save_line(m.when, to_line(m));
        const Battery& b = s.battery;
        tell(watcher.look_at_minute(m, b.present && !b.charging && !b.full, b.hours_left, steady()));
        if (const auto day = day_number(m.when); std::exchange(today, day) != day) forget_old(m.when);
        // After an update, systemd starts the new version.
        std::error_code error;
        if (fs::read_symlink("/proc/self/exe", error).string().ends_with(" (deleted)")) return 0;
    }
}

int watch_status() {
    std::error_code error;
    std::uint64_t bytes = 0;
    int days = 0;
    for (const auto& e : fs::directory_iterator(history_folder(), error))
        if (e.path().extension() == ".log") bytes += e.file_size(error), ++days;
    std::println("Recording is {}.", is_watching() ? "on" : "off");
    if (days) std::println("{} day{} in {}, {}. See them with: pc history", days, days == 1 ? "" : "s", tilde(history_folder()), human(static_cast<double>(bytes)));
    std::println("Turn it {}", is_watching() ? "off with: pc watch off" : "on with: pc watch on");
    return 0;
}

int watch_on() {
    std::error_code error;
    const auto program = fs::read_symlink("/proc/self/exe", error);
    if (program.parent_path().filename() != "bin") {
        std::println(stderr, "pc watch: this copy is not installed. Install it first with: cmake --install {}/build --prefix ~/.local", tilde(PC_SOURCE_DIR));
        return 1;
    }
    std::string path;  // as systemd wants it
    for (char c : program.string()) path += c == '%' ? "%%" : c == '"' || c == '\\' ? std::string{'\\', c} : std::string(1, c);
    const auto file = service_file();
    fs::create_directories(fs::path(file).parent_path(), error);
    {
        std::ofstream out(file);
        std::print(out, R"([Unit]
Description=pc: writes down what this computer is doing and warns about trouble

[Service]
ExecStart="{}" watch run
Restart=always
RestartSec=10
Nice=10
Slice=background.slice

[Install]
WantedBy=default.target
)", path);
        if (!out.flush()) {
            std::println(stderr, "pc watch: cannot write {}", tilde(file));
            return 1;
        }
    }
    if (!systemctl({"daemon-reload"}) || !systemctl({"enable", "--now", "--quiet", SERVICE})) return 1;
    for (int i = 0; i < 20 && !is_watching(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (!is_watching()) {
        std::println(stderr, "pc watch: it stopped right away. See why with: journalctl --user -u {}", SERVICE);
        return 1;
    }
    std::println("Recording is on, and starts by itself when you log in.");
    std::println("It keeps {} days in {}. The first minute shows up soon in: pc history", DAYS_KEPT, tilde(history_folder()));
    return 0;
}

int watch_off() {
    const auto file = service_file();
    if (access(file.c_str(), F_OK) != 0) {
        std::println("Recording was not on.");
        return 0;
    }
    if (!systemctl({"disable", "--now", "--quiet", SERVICE})) return 1;
    std::error_code error;
    fs::remove(file, error);
    systemctl({"daemon-reload"});
    std::println("Recording is off. What was recorded is still in {}.", tilde(history_folder()));
    return 0;
}

}  // namespace pc
