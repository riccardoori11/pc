#include "health.hpp"

#include <sys/statvfs.h>
#include <sys/utsname.h>

#include <algorithm>
#include <ctime>
#include <format>
#include <map>
#include <thread>

#include "base.hpp"
#include "repos.hpp"
#include "system.hpp"

namespace pc {

namespace {

// Local day number of a date written as 2026-12-02, or -1.
std::int64_t parse_day(std::string_view s) {
    const auto f = split(s, '-');
    if (f.size() != 3) return -1;
    std::tm t{};
    t.tm_year = static_cast<int>(number(f[0])) - 1900;
    t.tm_mon = static_cast<int>(number(f[1])) - 1;
    t.tm_mday = static_cast<int>(number(f[2]));
    return timegm(&t) / 86400;
}

Check support() {
    Check c{.name = "System version"};
    std::string end, name = "This system";
    const auto file = slurp("/etc/os-release");
    for (auto line : split(file, '\n')) {
        const auto eq = line.find('=');
        if (eq == line.npos) continue;
        auto v = line.substr(eq + 1);
        if (v.starts_with('"') && v.size() > 1) v = v.substr(1, v.size() - 2);
        if (line.starts_with("SUPPORT_END=")) end = v;
        if (line.starts_with("PRETTY_NAME=")) name = v.substr(0, v.find(" ("));
    }
    const auto day = parse_day(end);
    if (day < 0) {
        c.text = "no end-of-support date given";
        return c;
    }
    const auto left = day - day_number(std::time(nullptr));
    if (left < 0) {
        c.mark = Mark::Bad;
        c.text = std::format("{} stopped getting security fixes {} days ago", name, -left);
        c.advice = "upgrade to a newer release soon";
    } else {
        c.mark = left < 45 ? Mark::Look : Mark::Ok;
        c.text = std::format("{} is supported for {} more days", name, left);
        if (left < 45) c.advice = "plan the upgrade to the next release";
    }
    return c;
}

Check kernel() {
    Check c{.name = "Kernel"};
    const auto r = run({"rpm", "-q", "kernel-core", "--qf", "%{INSTALLTIME} %{VERSION}-%{RELEASE}.%{ARCH}\n"});
    double newest = 0;
    std::string version;
    for (auto line : split(r.out, '\n'))
        if (const auto f = words(line); f.size() == 2 && number(f[0]) > newest) newest = number(f[0]), version = f[1];
    if (r.code != 0 || newest == 0) {
        c.text = "could not read the installed kernels";
        return c;
    }
    utsname running{};
    uname(&running);
    if (version != running.release) {
        c.mark = Mark::Look;
        c.text = version + " is installed but not running";
        c.advice = "restart to use it";
        return c;
    }
    const int days = static_cast<int>((static_cast<double>(std::time(nullptr)) - newest) / 86400);
    c.mark = days > 60 ? Mark::Look : Mark::Ok;
    c.text = std::format("last updated {} days ago", days);
    if (days > 60) c.advice = "install system updates; see what is waiting with: dnf check-upgrade";
    return c;
}

Check services() {
    Check c{.name = "Services"};
    std::string failed;
    int answered = 0;
    for (const char* scope : {"--system", "--user"}) {
        const auto r = run({"systemctl", scope, "list-units", "--failed", "--plain", "--no-legend"});
        answered += r.code == 0;
        for (auto line : split(r.out, '\n'))
            if (const auto f = words(line); !f.empty()) failed += (failed.empty() ? "" : ", ") + std::string(f[0]);
    }
    if (!failed.empty()) {
        c.mark = Mark::Look;
        c.text = "failed: " + failed;
        c.advice = "see why with: systemctl status " + failed.substr(0, failed.find(','));
    } else {
        c.mark = answered == 2 ? Mark::Ok : Mark::Unknown;
        c.text = answered == 2 ? "none failed" : "could not ask systemd";
    }
    return c;
}

Check crashes(HealthReport& report) {
    Check c{.name = "Crashes"};
    const auto r = run({"coredumpctl", "list", "--no-pager", "-q", "--no-legend",
                        std::format("--since=-{}d", HealthReport::DAYS - 1)}, 30000);
    if (r.code < 0) {
        c.text = "could not read the crash list";
        return c;
    }
    const auto today = day_number(std::time(nullptr));
    std::map<std::string, int> count, week;
    int own = 0;
    for (auto line : split(r.out, '\n')) {
        // Fields: weekday date time zone pid uid gid signal corefile program [size]
        const auto f = words(line);
        if (f.size() < 10) continue;
        const auto age = today - parse_day(f[1]);
        if (age < 0 || age >= HealthReport::DAYS) continue;
        const auto slot = static_cast<std::size_t>(HealthReport::DAYS - 1 - age);
        // Programs you are writing crash all the time; only installed ones are news.
        const bool installed = std::ranges::any_of(
            std::array<std::string_view, 5>{"/usr/", "/opt/", "/snap/", "/var/lib/snapd/", "/app/"},
            [&](auto prefix) { return f[9].starts_with(prefix); });
        if (!installed) {
            ++report.own[slot];
            own += age < 7;
            continue;
        }
        ++report.installed[slot];
        const std::string name(f[9].substr(f[9].rfind('/') + 1));
        ++count[name];
        if (age < 7) ++week[name];
    }
    report.crashing.assign(count.begin(), count.end());
    std::ranges::stable_sort(report.crashing, std::greater{}, [](const auto& p) { return p.second; });
    std::vector<std::pair<int, std::string>> top;
    for (const auto& [name, n] : week) top.emplace_back(n, name);
    std::ranges::sort(top, std::greater{});
    const int worst = top.empty() ? 0 : top[0].first;
    // Hundreds from one program means it is stuck in a loop, not just buggy.
    c.mark = worst >= 200 ? Mark::Bad : worst >= 10 ? Mark::Look : Mark::Ok;
    if (worst >= 10) c.advice = top[0].second + " keeps crashing; look for an update";
    for (std::size_t i = 0; i < std::min<std::size_t>(top.size(), 4); ++i)
        c.text += std::format("{}{} {}x", i ? ", " : "this week: ", top[i].second, top[i].first);
    if (top.empty()) c.text = "no installed program this week";
    if (own) c.text += std::format("  (and {} in your own builds)", own);
    return c;
}

Check memory() {
    Snapshot s;
    Sampler{}.read_system(s);
    const double left = static_cast<double>(s.mem_available) / static_cast<double>(std::max<std::uint64_t>(s.mem_total, 1));
    return {.mark = left < 0.07 ? Mark::Bad : left < 0.15 ? Mark::Look : Mark::Ok, .name = "Memory",
            .text = std::format("{} available of {}", human(static_cast<double>(s.mem_available)),
                                human(static_cast<double>(s.mem_total))),
            .advice = left < 0.15 ? "see what is using it with: pc ram" : ""};
}

Check disk() {
    struct statvfs s{};
    if (statvfs(home().c_str(), &s) != 0 || !s.f_blocks) return {.name = "Disk", .text = "could not measure"};
    const double unit = static_cast<double>(s.f_frsize), total = static_cast<double>(s.f_blocks) * unit;
    const double left = static_cast<double>(s.f_bavail) * unit;
    return {.mark = left < total * 0.05 ? Mark::Bad : left < total * 0.15 ? Mark::Look : Mark::Ok, .name = "Disk",
            .text = std::format("{} free of {}", human(left), human(total)),
            .advice = left < total * 0.15 ? "see what can go with: pc clean" : ""};
}

Check battery() {
    const Battery b = read_battery();
    if (!b.present) return {.name = "Battery", .text = "none found"};
    return {.mark = b.health < 0.6 ? Mark::Bad : b.health < 0.75 ? Mark::Look : Mark::Ok, .name = "Battery",
            .text = std::format("holds {:.0f}% of its original charge after {} cycles", b.health * 100, b.cycles),
            .advice = b.limit == 100 ? "a charge limit of 80% (System Settings, Power) slows the wear" : ""};
}

Check logs() {
    const auto out = run({"journalctl", "--disk-usage"}).out;
    const auto at = out.find("take up ");
    if (at == out.npos) return {.name = "System logs", .text = "could not measure"};
    const auto amount = words(std::string_view(out).substr(at + 8))[0];
    const char unit = amount.back();
    const double gb = number(amount) * (unit == 'T' ? 1000 : unit == 'G' ? 1 : 0.001);
    return {.mark = gb > 2 ? Mark::Look : Mark::Ok, .name = "System logs",
            .text = std::format("{} {}B", amount.substr(0, amount.size() - 1), unit),
            .advice = gb > 2 ? "trim with: sudo journalctl --vacuum-size=500M" : ""};
}

}  // namespace

HealthReport read_health() {
    HealthReport r;
    r.checks.resize(8);
    {
        std::vector<std::jthread> threads;
        auto start = [&](std::size_t i, auto f) { threads.emplace_back([&r, i, f] { r.checks[i] = f(); }); };
        start(0, support), start(1, kernel), start(2, services), start(3, [&r] { return crashes(r); });
        start(4, memory), start(5, disk), start(6, battery), start(7, logs);
    }
    std::ranges::stable_sort(r.checks, {}, [](const Check& c) {
        return c.mark == Mark::Bad ? 0 : c.mark == Mark::Look ? 1 : 2;
    });
    return r;
}

}  // namespace pc
