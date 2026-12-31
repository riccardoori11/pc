// pc: see what this computer is doing.
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <clocale>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <functional>
#include <iostream>
#include <map>
#include <print>
#include <thread>

#include "dashboard.hpp"
#include "leftovers.hpp"
#include "terminal.hpp"
#include "tmux.hpp"
#include "update.hpp"
#include "views.hpp"
#include "watch.hpp"

namespace {

using namespace pc;

constexpr const char* USAGE = R"(pc                 live dashboard: charts, apps, disk, cleaning, projects, health

pc ram             what is using memory
pc disk [FOLDER]   what is using disk space (your home folder if none is given)
pc clean           which caches can be cleared
pc clean NAME...   clear them, after asking
pc leftovers       apps installed twice, and data that removed apps left behind
pc leftovers NAME  move that data to the trash, after asking
pc repos           git projects with work only on this computer
pc health          updates, crashes, services, battery
pc history [WHEN]  the last hour, day or week, if pc was recording
pc watch on|off    record in the background, and warn about trouble
pc tmux            memory, processor and battery, for tmux's status bar
pc update          get the newest pc, build it and install it

The dashboard's keys are listed along its bottom line. The mouse works too.
)";

bool on_screen() { return isatty(STDOUT_FILENO); }
bool colors() { return on_screen() && !std::getenv("NO_COLOR"); }

// Draws one report as wide as the terminal and as tall as it needs.
int print_report(int height, const std::function<void(Canvas&, int)>& draw) {
    const int width = on_screen() ? std::clamp(terminal_size().first, 50, 180) : 120;
    Canvas canvas(width, height);
    draw(canvas, width);
    std::print("{}", to_text(canvas, colors()));
    return 0;
}

List still() { return {.selected = -1}; }

int ram() {
    Sampler sampler;
    Snapshot s;
    sampler.read_system(s);
    sampler.read_apps(s);
    std::this_thread::sleep_for(std::chrono::milliseconds(500));  // processor use needs two looks
    sampler.read_system(s);
    sampler.read_apps(s);
    const int rows = std::min<int>(15, static_cast<int>(s.apps.size())), map = colors() ? 13 : 0;
    return print_report(rows + map + 6, [&](Canvas& c, int w) {
        const auto used = static_cast<double>(s.mem_used()), total = static_cast<double>(s.mem_total);
        int x = 1 + c.text(1, 0, std::format("Memory {:.0f}%  ", used / total * 100), {.fg = heat(used / total), .bold = true});
        const auto label = std::format("  {} used, {} free to use, {} in swap", human(used),
                                       human(static_cast<double>(s.mem_available)), human(static_cast<double>(s.swap_used)));
        const int bar = std::max(8, w - x - text_width(label) - 1);
        draw_memory_bar(c, x, 0, bar, s);
        c.text(x + bar, 0, label, {.fg = color::dim});
        if (map) draw_app_map(c, {1, 2, w - 1, map - 1}, s);
        LiveUi ui;
        ui.list = still();
        draw_apps(c, {0, 2 + map, w, rows + 3}, s, ui);
    });
}

int disk(std::string folder) {
    char* real = realpath(folder.c_str(), nullptr);
    struct stat st{};
    if (!real || stat(real, &st) != 0 || !S_ISDIR(st.st_mode)) {
        std::println(stderr, "pc disk: '{}' is not a folder", folder);
        std::free(real);
        return 2;
    }
    folder = real;
    std::free(real);
    Progress p;
    const auto tree = scan(folder, p);
    const int rows = std::clamp(static_cast<int>(disk_items(*tree).size()), 1, 15), map = colors() ? 15 : 0;
    return print_report(rows + map + 6, [&](Canvas& c, int w) {
        draw_disk_usage(c, 1, 0, w - 2);
        if (map) draw_disk_map(c, {1, 2, w - 1, map - 1}, *tree);
        List list = still();
        draw_disk_list(c, {0, 2 + map, w, rows + 2}, *tree, list);
    });
}

int clean_report() {
    Progress p;
    const auto tree = scan(home(), p);
    const auto report = find_cleanable(*tree);
    const int caches = std::max(1, static_cast<int>(report.caches.size()));
    const int look = std::clamp(static_cast<int>(report.look.size()), 1, 15);
    print_report(caches + look + 7, [&](Canvas& c, int w) {
        draw_clean_total(c, 1, 0, w - 2, report);
        List a = still(), b = still();
        draw_caches(c, {0, 2, w, caches + 2}, report, a, nullptr);
        draw_candidates(c, {0, caches + 4, w, look + 2}, report, b);
    });
    if (!report.caches.empty())
        std::println("Clear one with: pc clean {}", std::ranges::find_if(report.caches, std::not_fn(&CacheUse::running)) != report.caches.end()
                                                          ? std::ranges::find_if(report.caches, std::not_fn(&CacheUse::running))->cache->name
                                                          : "NAME");
    return 0;
}

int clean(const std::vector<std::string>& names) {
    std::vector<const Cache*> chosen;
    for (const auto& name : names) {
        const auto it = std::ranges::find(caches(), name, &Cache::name);
        if (it == caches().end()) {
            std::print(stderr, "pc clean: no cache called '{}'. Choose from:", name);
            for (const auto& c : caches()) std::print(stderr, " {}", c.name);
            std::println(stderr, "");
            return 2;
        }
        chosen.push_back(&*it);
    }
    int code = 0;
    for (const Cache* c : chosen) {
        if (in_use(*c)) {
            std::println("{}: close the app first, then run this again", c->name);
            code = 1;
            continue;
        }
        std::println("{}: {}", c->name, c->note);
        for (const auto& f : c->folders) std::println("  everything inside ~/{}", f);
        std::print("Permanently delete {}? Type yes: ", human(static_cast<double>(cache_size(*c))));
        std::fflush(stdout);
        std::string answer;
        if (!std::getline(std::cin, answer) || answer != "yes") {
            std::println("{}Kept.", std::cin ? "" : "\n");
            continue;
        }
        std::atomic<std::uint64_t> removed{};
        const Emptied r = empty_cache(*c, removed);
        if (!r.refused.empty()) std::println("Kept: {}.", r.refused);
        else if (r.failed) std::println("Deleted {} files; {} items could not be deleted.", r.removed, r.failed);
        else std::println("Deleted {} files.", r.removed);
        if (!r.refused.empty() || r.failed) code = 1;
    }
    return code;
}

int leftovers_report() {
    const auto report = find_leftovers();
    const int twins = twins_height(report), left = std::max(1, static_cast<int>(report.left.size())) + 2;
    print_report(twins + left, [&](Canvas& c, int w) {
        draw_twins(c, {0, 0, w, twins}, report);
        draw_leftovers(c, {0, twins, w, left}, report);
    });
    if (!report.problem.empty()) std::println("{}", report.problem);
    if (!report.left.empty()) std::println("Move one to the trash with: pc leftovers {}", report.left[0].name);
    return 0;
}

int leftovers(const std::vector<std::string>& names) {
    const auto report = find_leftovers();
    std::vector<const Leftover*> chosen;
    for (const auto& name : names) {
        const auto it = std::ranges::find(report.left, name, &Leftover::name);
        if (it == report.left.end()) {
            std::println(stderr, "pc leftovers: nothing left behind by '{}'. See the list with: pc leftovers", name);
            return 2;
        }
        chosen.push_back(&*it);
    }
    int code = 0;
    for (const Leftover* l : chosen) {
        std::println("{}: used {}. It can hold logins, bookmarks and saved files.", l->name, ago(l->used));
        for (const auto& f : l->folders) std::println("  {}", tilde(f));
        std::print("Move {} to the trash? Type yes: ", human(static_cast<double>(l->bytes)));
        std::fflush(stdout);
        std::string answer;
        if (!std::getline(std::cin, answer) || answer != "yes") {
            std::println("{}Kept.", std::cin ? "" : "\n");
            continue;
        }
        if (const auto why = move_to_trash(*l); !why.empty()) {
            std::println("Not finished: {}.", why);
            code = 1;
        } else {
            std::println("Moved to the trash. Empty the trash to get the space back.");
        }
    }
    return code;
}

int tmux() {
    Sampler sampler;
    Snapshot s;
    sampler.read_system(s);
    std::this_thread::sleep_for(std::chrono::milliseconds(400));  // processor use needs two looks
    sampler.read_system(s);
    double load = 0;
    getloadavg(&load, 1);
    std::println("{}", tmux_line(s, load));
    return 0;
}

int repos() {
    const auto report = read_repos();
    std::vector<const Repo*> risky;
    for (const auto& r : report.repos)
        if (r.risk > 0) risky.push_back(&r);
    const int rows = std::max(1, static_cast<int>(risky.size()));
    return print_report(rows + 14, [&](Canvas& c, int w) {
        draw_activity(c, {0, 0, w, 11}, report);
        List list = still();
        draw_repos(c, {0, 11, w, rows + 2}, risky, list);
    });
}

int health() {
    const auto report = read_health();
    const int h = checks_height(report);
    return print_report(h + 15, [&](Canvas& c, int w) {
        draw_checks(c, {0, 0, w, h}, report);
        draw_crashes(c, {0, h, w, 9}, report);
        draw_battery(c, {0, h + 9, w, 5}, read_battery());
    });
}

int history(const std::string& when) {
    const auto periods = history_periods();
    const auto it = std::ranges::find(periods, std::string_view(when), &Period::name);
    if (it == periods.end()) {
        std::println(stderr, "pc history: choose hour, day or week, not '{}'", when);
        return 2;
    }
    HistoryUi ui{.period = static_cast<int>(it - periods.begin())};
    ui.to = std::time(nullptr);
    ui.from = ui.to - it->seconds;
    const auto h = read_history(ui.from, ui.to);
    const int rows = h.moments.empty() ? 4 : 32;
    return print_report(rows, [&](Canvas& c, int w) { draw_history(c, {0, 0, w, rows}, h, ui, is_watching()); });
}

// Prints what can follow these words, one per line, for completions/pc.bash.
int complete(const std::vector<std::string>& before) {
    if (before.empty()) {
        for (const char* command : {"ram", "disk", "clean", "leftovers", "repos", "health", "history", "watch", "tmux", "update", "help"}) std::println("{}", command);
    } else if (before.size() == 1 && before[0] == "history") {
        for (const auto& p : history_periods()) std::println("{}", p.name);
    } else if (before.size() == 1 && before[0] == "watch") {
        std::print("on\noff\n");
    } else if (before[0] == "clean") {
        const auto exists = [](const auto& folder) { return access((home() + "/" + folder).c_str(), F_OK) == 0; };
        for (const auto& c : caches())
            if (!std::ranges::contains(before, c.name) && std::ranges::any_of(c.folders, exists)) std::println("{}", c.name);
    } else if (before[0] == "leftovers") {
        for (const auto& l : find_leftovers().left)
            if (!std::ranges::contains(before, l.name)) std::println("{}", l.name);
    }
    return 0;
}

int start(const std::vector<std::string>& args) {
    if (args.empty()) {
        if (isatty(STDIN_FILENO) && on_screen()) return dashboard();
        return ram();  // no screen to take over
    }
    const std::string& what = args[0];
    if (what == "--complete") return complete({args.begin() + 1, args.end()});
    if (what == "help" || std::ranges::any_of(args, [](const auto& a) { return a == "-h" || a == "--help"; })) {
        std::print("{}", USAGE);
        return 0;
    }
    if (what == "disk" && args.size() <= 2) return disk(args.size() == 2 ? args[1] : home());
    if (what == "clean") return args.size() == 1 ? clean_report() : clean({args.begin() + 1, args.end()});
    if (what == "leftovers") return args.size() == 1 ? leftovers_report() : leftovers({args.begin() + 1, args.end()});
    if (what == "history" && args.size() <= 2) return history(args.size() == 2 ? args[1] : "day");
    if (what == "watch" && args.size() == 1) return watch_status();
    if (what == "watch" && args.size() == 2) {
        const std::map<std::string, int (*)()> switches{{"on", watch_on}, {"off", watch_off}, {"run", watch_run}};
        if (const auto it = switches.find(args[1]); it != switches.end()) return it->second();
    }
    if (what == "update" && args.size() == 1) return update(colors());
    const std::map<std::string, int (*)()> simple{{"ram", ram}, {"tmux", tmux}, {"repos", repos}, {"health", health}};
    if (const auto it = simple.find(what); it != simple.end() && args.size() == 1) return it->second();
    std::print(stderr, "pc: did not understand '{}'\n\n{}", args.back(), USAGE);
    return 2;
}

}  // namespace

int main(int argc, char** argv) {
    std::setlocale(LC_CTYPE, "");
    try {
        return start({argv + 1, argv + argc});
    } catch (const std::exception& e) {
        std::println(stderr, "pc: {}", e.what());
        return 1;
    }
}
