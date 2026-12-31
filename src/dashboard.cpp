// The full-screen live view. Background threads gather data and wake the screen
// up when there is something new; only the main thread draws.
#include "dashboard.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <ctime>
#include <format>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

#include "terminal.hpp"
#include "views.hpp"
#include "watch.hpp"

namespace pc {

namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

enum Tab { LIVE, DISK, CLEAN, REPOS, HEALTH, HISTORY, TABS };
constexpr std::array NAMES{"Live", "Disk", "Clean", "Repos", "Health", "History"};

// A result that a background thread fills in and the screen picks up.
template <class T>
class Slot {
public:
    void set(std::shared_ptr<const T> v) {
        {
            std::lock_guard lock(mutex_);
            value_ = std::move(v);
        }
        Terminal::wake();
    }
    std::shared_ptr<const T> get() const {
        std::lock_guard lock(mutex_);
        return value_;
    }

private:
    mutable std::mutex mutex_;
    std::shared_ptr<const T> value_;
};

struct Question {
    std::string title;
    std::vector<std::string> lines;
    std::string yes;
    std::function<void()> action;
    std::string force{};  // a harsher answer, if there is one
    std::function<void()> force_action{};
};

class Dashboard {
public:
    int run() {
        Terminal terminal;
        Screen screen;
        sampler_ = std::jthread([this](std::stop_token stop) { sample(stop); });
        while (!quit_ && !terminal.should_quit()) {
            finish_clean();
            const auto [w, h] = terminal_size();
            Canvas canvas(w, h);
            if (w < 50 || h < 14) canvas.text(1, 0, "Make this window a little bigger.");
            else draw(canvas);
            screen.present(canvas);
            const bool busy = tab_waiting() || cleaning_;
            // Moving the mouse sends a flood of events, and most change nothing on screen.
            const auto drawn = Clock::now();
            bool same = true;
            while (same && Clock::now() - drawn < 500ms) {
                const auto events = terminal.wait(busy ? 100 : 1000);
                same = !events.empty();
                for (const Event& e : events) same = !on_event(e) && same;
            }
            if (repaint_) screen.reset(), repaint_ = false;
        }
        scan_progress_.stop = true;
        return 0;
    }

private:
    // ------------------------------------------------------------ data

    void sample(std::stop_token stop) {
        Sampler sampler;
        Snapshot s;
        std::mutex m;
        std::condition_variable_any timer;
        std::unique_lock lock(m);
        for (unsigned tick = 0; !stop.stop_requested(); ++tick) {
            sampler.read_system(s);
            if (tick % 4 == 0) sampler.read_apps(s);
            live_.set(std::make_shared<const Snapshot>(s));
            timer.wait_for(lock, stop, 500ms, [] { return false; });
        }
    }

    // Everything but the live view is read when its tab is first opened.
    void load(Tab tab) {
        if ((tab == DISK || tab == CLEAN) && !scan_.joinable()) {
            scan_progress_.files = scan_progress_.bytes = 0;
            scan_ = std::jthread([this] {
                std::shared_ptr<const Node> tree = scan(home(), scan_progress_);
                if (scan_progress_.stop) return;
                clean_.set(std::make_shared<const CleanReport>(find_cleanable(*tree)));
                tree_.set(std::move(tree));
            });
        }
        if (tab == REPOS && !repo_thread_.joinable())
            repo_thread_ = std::jthread([this] { repos_.set(std::make_shared<const RepoReport>(read_repos())); });
        if (tab == HEALTH && !health_thread_.joinable())
            health_thread_ = std::jthread([this] { health_.set(std::make_shared<const HealthReport>(read_health())); });
    }

    void refresh(Tab tab) {
        if (tab == DISK || tab == CLEAN) {
            if (cleaning_ || (scan_.joinable() && !tree_.get())) return;
            scan_ = {};
            tree_.set(nullptr);
            clean_.set(nullptr);
        } else if (tab == REPOS && repos_.get()) {
            repo_thread_ = {};
            repos_.set(nullptr);
        } else if (tab == HEALTH && health_.get()) {
            health_thread_ = {};
            health_.set(nullptr);
        }
    }

    bool tab_waiting() const {
        switch (tab_) {
            case DISK: case CLEAN: return !tree_.get();
            case REPOS: return !repos_.get();
            case HEALTH: return !health_.get();
            case HISTORY: return false;
            default: return !live_.get();
        }
    }

    // ------------------------------------------------------------ drawing

    void draw(Canvas& c) {
        load(tab_);
        const auto live = live_.get();
        draw_header(c, live.get());
        const Rect body{0, 2, c.width(), c.height() - 3};
        if (tab_waiting()) draw_waiting(c, body);
        else if (tab_ == LIVE) draw_live(c, body, *live);
        else if (tab_ == DISK) draw_disk(c, body);
        else if (tab_ == CLEAN) draw_clean(c, body);
        else if (tab_ == REPOS) draw_projects(c, body);
        else if (tab_ == HISTORY) draw_past(c, body);
        else draw_health(c, body, live.get());
        draw_footer(c);
        if (question_) draw_question(c);
    }

    void draw_header(Canvas& c, const Snapshot* s) {
        c.fill({0, 0, c.width(), 1}, color::track);
        int x = c.text(0, 0, " pc ", {.fg = color::black, .bg = color::blue, .bold = true}) + 1;
        for (int i = 0; i < TABS; ++i) {
            const bool on = i == tab_;
            const auto label = on || c.width() >= 66 ? std::format(" {} {} ", i + 1, NAMES[static_cast<std::size_t>(i)]) : std::format(" {} ", i + 1);
            tabs_[static_cast<std::size_t>(i)] = {x, 0, text_width(label), 1};
            x += c.text(x, 0, label, {.fg = on ? color::text : color::dim, .bg = on ? color::select : color::track, .bold = on});
        }
        const std::time_t now = std::time(nullptr);
        std::tm t{};
        localtime_r(&now, &t);
        std::string right = std::format("{:02}:{:02} ", t.tm_hour, t.tm_min);
        // Most useful first, until there is no more room.
        bool room = true;
        auto add = [&](const std::string& what) {
            room = room && x + text_width(what) + 3 + text_width(right) < c.width();
            if (room) right = what + "   " + right;
        };
        if (s) {
            const Battery& b = s->battery;
            if (b.present) add(std::format("{} {:.0f}%", x + 25 < c.width() ? "battery" : "bat", b.level * 100));
            if (b.present && b.watts >= 0.5) add(std::format("{} {:.0f} W", b.charging ? "charging at" : "using", b.watts));
            if (s->fan >= 0) add(s->fan > 0 ? std::format("fan {:.0f} rpm", s->fan) : "fan off");
            add("up " + human_age(s->uptime));
        }
        if (x + text_width(right) < c.width()) c.text_right(c.width(), 0, right, {.fg = color::dim});
    }

    void draw_footer(Canvas& c) {
        const int y = c.height() - 1;
        if (Clock::now() < notice_until_) {
            c.text(1, y, notice_, {.fg = color::yellow, .bold = true});
            return;
        }
        if (cleaning_) {
            c.text(1, y, std::format("Deleting… {} files so far", removed_.load()), {.fg = color::yellow, .bold = true});
            return;
        }
        using Hint = std::pair<const char*, const char*>;
        std::vector<Hint> hints;
        if (live_ui_.typing) hints = {{"type", "to filter"}, {"Enter", "keep"}, {"Esc", "clear"}};
        else if (tab_ == LIVE) hints = {{"↑↓", "move"}, {"Enter", "processes"}, {"s", live_.get() ? sort_name(next_sort(live_ui_.sort, *live_.get())) : "sort"}, {"m", live_ui_.map ? "list" : "map"}, {"/", "filter"}, {"x", "quit app"}};
        else if (tab_ == DISK) hints = {{"↑↓", "move"}, {"Enter", "go in"}, {"←", "go back"}, {"o", "open folder"}, {"r", "rescan"}};
        else if (tab_ == CLEAN) hints = {{"↑↓", "move"}, {"Space", "tick"}, {"a", "tick all"}, {"d", "delete ticked"}, {"o", "open folder"}, {"r", "rescan"}};
        else if (tab_ == REPOS) hints = {{"↑↓", "move"}, {"a", all_repos_ ? "only unsaved" : "show all"}, {"o", "open folder"}, {"r", "refresh"}};
        else if (tab_ == HISTORY) hints = {{"←→", "look at a moment"}, {"p", history_periods()[next_period()].title}, {"s", history_ui_.by_cpu ? "by memory" : "by processor"}};
        else hints = {{"r", "check again"}};
        hints.insert(hints.end(), {{"Tab", "next page"}, {"q", "close"}});
        int x = 1;
        for (const auto& [key, what] : hints) {
            if (x + text_width(key) + text_width(what) + 2 > c.width()) break;
            x += c.text(x, y, key, {.fg = color::blue, .bold = true}) + 1;
            x += c.text(x, y, what, {.fg = color::dim}) + 3;
        }
    }

    void draw_waiting(Canvas& c, const Rect& r) {
        static constexpr std::array spin{"▖", "▘", "▝", "▗"};
        const auto frame = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count() / 120;
        std::string what = "Reading";
        if (tab_ == DISK || tab_ == CLEAN)
            what = std::format("Measuring your home folder: {} files, {}", scan_progress_.files.load(),
                               human(static_cast<double>(scan_progress_.bytes.load())));
        else if (tab_ == REPOS) what = "Looking through your git projects";
        else if (tab_ == HEALTH) what = "Checking this computer";
        const int x = r.x + (r.w - text_width(what) - 2) / 2, y = r.y + r.h / 2;
        c.text(x, y, spin[static_cast<std::size_t>(frame % 4)], {.fg = color::blue, .bold = true});
        c.text(x + 2, y, what, {.fg = color::dim});
    }

    void draw_live(Canvas& c, const Rect& r, const Snapshot& s) {
        const int charts = std::clamp(r.h / 3, 6, 12);
        draw_charts(c, {r.x, r.y, r.w, charts}, s);
        const Rect rest{r.x, r.y + charts, r.w, r.h - charts};
        const auto rows = live_rows(s, live_ui_);
        const auto at = static_cast<std::size_t>(std::max(0, live_ui_.list.selected));
        const std::string current = at < rows.size() ? rows[at].app->name : "";
        if (live_ui_.map) {
            draw_app_map(c, {rest.x + 1, rest.y, rest.w - 1, rest.h}, s, current);
        } else {
            const int side = r.w >= 150 ? r.w / 3 : 0;
            draw_apps(c, {rest.x, rest.y, rest.w - side, rest.h}, s, live_ui_);
            if (side) draw_app_map(c, {rest.x + rest.w - side + 1, rest.y, side - 1, rest.h}, s, current);
        }
    }

    void draw_disk(Canvas& c, const Rect& r) {
        const auto tree = tree_.get();
        if (tree != shown_tree_) {  // a new scan: start again at the top
            shown_tree_ = tree;
            folder_ = tree.get();
            disk_list_ = {};
        }
        draw_disk_usage(c, r.x + 1, r.y, r.w - 2);
        const Rect rest{r.x, r.y + 1, r.w, r.h - 1};
        if (r.w >= 100) {
            const int list = r.w * 45 / 100;
            draw_disk_list(c, {rest.x, rest.y, list, rest.h}, *folder_, disk_list_);
            draw_disk_map(c, {rest.x + list + 1, rest.y, rest.w - list - 1, rest.h}, *folder_, disk_list_.selected);
        } else {
            const int map = rest.h / 2;
            draw_disk_map(c, {rest.x + 1, rest.y, rest.w - 1, map}, *folder_, disk_list_.selected);
            draw_disk_list(c, {rest.x, rest.y + map, rest.w, rest.h - map}, *folder_, disk_list_);
        }
    }

    void draw_clean(Canvas& c, const Rect& r) {
        const auto report = clean_.get();
        if (!report) return;
        draw_clean_total(c, r.x + 1, r.y, r.w - 2, *report);
        const int caches = static_cast<int>(report->caches.size()), look = static_cast<int>(report->look.size());
        // One selection runs through both boxes.
        clean_at_ = std::clamp(clean_at_, 0, std::max(0, caches + look - 1));
        cache_list_.selected = clean_at_ < caches ? clean_at_ : -1;
        look_list_.selected = clean_at_ >= caches ? clean_at_ - caches : -1;
        const int upper = std::min(std::max(caches, 1) + 2, std::max(5, (r.h - 1) * 6 / 10));
        draw_caches(c, {r.x, r.y + 1, r.w, upper}, *report, cache_list_, &ticked_);
        draw_candidates(c, {r.x, r.y + 1 + upper, r.w, r.h - 1 - upper}, *report, look_list_);
    }

    std::vector<const Repo*> visible_repos(const RepoReport& report) const {
        std::vector<const Repo*> out;
        for (const auto& p : report.repos)
            if (all_repos_ || p.risk > 0) out.push_back(&p);
        return out;
    }

    void draw_projects(Canvas& c, const Rect& r) {
        const auto report = repos_.get();
        const int activity = r.h >= 24 ? 11 : 0;
        activity_ = {r.x, r.y, r.w, activity};
        if (activity) draw_activity(c, activity_, *report, hovered_);
        const Rect rest{r.x, r.y + activity, r.w, r.h - activity};
        const auto shown = visible_repos(*report);
        const int side = r.w >= 130 ? r.w * 35 / 100 : 0;
        draw_repos(c, {rest.x, rest.y, rest.w - side, rest.h}, shown, repo_list_);
        if (side && !shown.empty())
            draw_repo_detail(c, {rest.x + rest.w - side, rest.y, side, rest.h}, *shown[static_cast<std::size_t>(repo_list_.selected)]);
    }

    std::size_t next_period() const { return (static_cast<std::size_t>(history_ui_.period) + 1) % history_periods().size(); }

    void draw_past(Canvas& c, const Rect& r) {
        if (Clock::now() >= history_until_) {
            history_ui_.to = std::time(nullptr);
            history_ui_.from = history_ui_.to - history_periods()[static_cast<std::size_t>(history_ui_.period)].seconds;
            history_ = read_history(history_ui_.from, history_ui_.to);
            recording_ = is_watching();
            history_until_ = Clock::now() + 30s;
        }
        draw_history(c, r, history_, history_ui_, recording_);
    }

    void draw_health(Canvas& c, const Rect& r, const Snapshot* s) {
        const auto report = health_.get();
        const int least = r.h >= 28 ? 14 : r.h >= 19 ? 9 : 0;
        const int checks = std::min(r.h - least, checks_height(*report));
        const int lower = least ? std::min(r.h - checks, 24) : 0;
        draw_checks(c, {r.x, r.y, r.w, checks}, *report);
        if (!lower) return;
        const int battery = lower >= 14 ? 5 : 0;
        draw_crashes(c, {r.x, r.y + checks, r.w, lower - battery}, *report);
        if (battery && s) draw_battery(c, {r.x, r.y + checks + lower - battery, r.w, battery}, s->battery);
    }

    void draw_question(Canvas& c) {
        int w = text_width(question_->title) + 10;
        for (const auto& l : question_->lines) w = std::max(w, text_width(l) + 4);
        w = std::clamp(w, 44, c.width() - 4);
        const int h = std::min(static_cast<int>(question_->lines.size()) + 5, c.height() - 2);
        const Rect r{(c.width() - w) / 2, (c.height() - h) / 2, w, h};
        c.fill({r.x - 1, r.y, r.w + 2, r.h}, Rgb{18, 20, 34});
        c.box(r, question_->title, "", color::red);
        const Rect in = r.inner();
        for (int i = 0; i < std::min(static_cast<int>(question_->lines.size()), in.h - 2); ++i)
            c.text(in.x, in.y + i, question_->lines[static_cast<std::size_t>(i)], {}, in.w);
        int x = in.x;
        const int y = in.y + in.h - 1;
        x += c.text(x, y, " y ", {.fg = color::black, .bg = color::red, .bold = true}) + 1;
        x += c.text(x, y, question_->yes, {.fg = color::text}) + 3;
        if (!question_->force.empty()) {
            x += c.text(x, y, " f ", {.fg = color::black, .bg = color::orange, .bold = true}) + 1;
            x += c.text(x, y, question_->force, {.fg = color::text}) + 3;
        }
        x += c.text(x, y, " n ", {.fg = color::black, .bg = color::dim, .bold = true}) + 1;
        c.text(x, y, "cancel", {.fg = color::text});
    }

    // ------------------------------------------------------------ input

    void notice(std::string s) {
        notice_ = std::move(s);
        notice_until_ = Clock::now() + 5s;
    }

    // Returns whether the screen may look different now.
    bool on_event(const Event& e) {
        if (e.key == Key::Move || e.key == Key::Click) {
            const auto day = tab_ == REPOS && !tab_waiting() ? activity_day_at(activity_, e.x, e.y) : std::nullopt;
            bool changed = std::exchange(hovered_, day) != day;
            if (tab_ == HISTORY) {
                const auto column = history_ui_.charts.has(e.x, e.y) ? std::optional(e.x - history_ui_.charts.x) : std::nullopt;
                changed |= std::exchange(history_ui_.column, column) != column;
            }
            if (e.key == Key::Move) return changed;
        }
        act_on(e);
        return true;
    }

    void act_on(const Event& e) {
        const char k = e.key == Key::Char ? e.ch : '\0';
        if (k == 3) {  // Ctrl+C
            quit_ = true;
            return;
        }
        if (question_) {
            if (k == 'y' || k == 'Y') {
                const auto action = std::move(question_->action);
                question_.reset();
                action();
            } else if ((k == 'f' || k == 'F') && question_->force_action) {
                const auto action = std::move(question_->force_action);
                question_.reset();
                action();
            } else if (k == 'n' || k == 'N' || k == 'q' || e.key == Key::Esc) {
                question_.reset();
            }
            return;
        }
        if (live_ui_.typing) {
            type_filter(e, k);
            return;
        }
        if (k == 'q') quit_ = true;
        else if (k == 12) repaint_ = true;  // Ctrl+L
        else if (k >= '1' && k < '1' + TABS) tab_ = static_cast<Tab>(k - '1');
        else if (e.key == Key::Tab) tab_ = static_cast<Tab>((tab_ + 1) % TABS);
        else if (e.key == Key::BackTab) tab_ = static_cast<Tab>((tab_ + TABS - 1) % TABS);
        else if (k == 'r' && tab_ != LIVE) refresh(tab_);
        else if (e.key == Key::Click && e.y == 0) {
            for (int i = 0; i < TABS; ++i)
                if (tabs_[static_cast<std::size_t>(i)].has(e.x, e.y)) tab_ = static_cast<Tab>(i);
        } else if (!tab_waiting()) {
            const int step = e.key == Key::Up || k == 'k'     ? -1
                             : e.key == Key::Down || k == 'j' ? 1
                             : e.key == Key::WheelUp          ? -3
                             : e.key == Key::WheelDown        ? 3
                             : e.key == Key::PageUp           ? -10
                             : e.key == Key::PageDown         ? 10
                             : e.key == Key::Home || k == 'g' ? -1000000
                             : e.key == Key::End || k == 'G'  ? 1000000
                                                              : 0;
            if (tab_ == LIVE) live_event(e, k, step);
            else if (tab_ == DISK) disk_event(e, k, step);
            else if (tab_ == CLEAN) clean_event(e, k, step);
            else if (tab_ == REPOS) repo_event(e, k, step);
            else if (tab_ == HISTORY) history_event(e, k);
        }
    }

    void type_filter(const Event& e, char k) {
        if (e.key == Key::Enter) live_ui_.typing = false;
        else if (e.key == Key::Esc) live_ui_.typing = false, live_ui_.filter.clear();
        else if (e.key == Key::Backspace && !live_ui_.filter.empty()) live_ui_.filter.pop_back();
        else if (k >= ' ' && k < 127) live_ui_.filter += k;
    }

    void live_event(const Event& e, char k, int step) {
        const auto s = live_.get();
        auto rows = live_rows(*s, live_ui_);
        List& list = live_ui_.list;
        list.count = static_cast<int>(rows.size());
        bool open = e.key == Key::Enter;
        if (step) list.move(step);
        if (e.key == Key::Click)
            if (const int i = list.index_at(e.x, e.y); i >= 0 && !live_ui_.map) open = i == list.selected, list.selected = i;
        if (k == 's') live_ui_.sort = next_sort(live_ui_.sort, *s);
        if (k == 'm') live_ui_.map = !live_ui_.map;
        if (k == '/') live_ui_.typing = true, live_ui_.map = false, live_ui_.filter.clear();
        if (e.key == Key::Esc) live_ui_.filter.clear();
        if (rows.empty()) return;
        const LiveRow row = rows[static_cast<std::size_t>(std::clamp(list.selected, 0, list.count - 1))];
        live_ui_.selected_key = row.app->name + (row.process ? std::format(":{}", row.process->pid) : "");
        if (open || (e.key == Key::Right && !row.process) || e.key == Key::Left) {
            if (live_ui_.open.erase(row.app->name) == 0 && e.key != Key::Left) live_ui_.open.insert(row.app->name);
            live_ui_.selected_key = row.app->name;
        }
        if (k == 'x') ask_quit(row);
    }

    void ask_quit(const LiveRow& row) {
        const App& app = *row.app;
        if (const auto why = protected_reason(row.process ? std::vector{*row.process} : app.processes); !why.empty()) {
            notice(std::format("Not closing {}: {}.", app.name, why));
            return;
        }
        std::vector<Process> targets = row.process ? std::vector{*row.process} : top_processes(app);
        std::vector<std::string> lines;
        if (row.process) {
            lines = {std::format("Process {} of {}, using {}.", row.process->pid, app.name, human(static_cast<double>(row.process->ram)))};
        } else {
            lines = {std::format("{} process{}, using {}.", app.processes.size(), app.processes.size() == 1 ? "" : "es",
                                 human(static_cast<double>(app.ram)))};
        }
        lines.push_back("Quitting asks it to close normally, but unsaved work may be lost.");
        lines.push_back("Forcing is for when it is frozen: it stops at once and saves nothing.");
        question_ = Question{std::format("Quit {}?", app.name), lines, "quit it", [this, targets, name = app.name] {
            const int n = ask_to_quit(targets);
            notice(n ? std::format("Asked {} to close.", name) : std::format("{} could not be closed.", name));
        }, "force it", [this, all = row.process ? std::vector{*row.process} : app.processes, name = app.name] {
            const int left = force_quit(all);
            notice(left ? std::format("{} of {} processes of {} did not stop.", left, all.size(), name) : std::format("Stopped {}.", name));
        }};
    }

    void disk_event(const Event& e, char k, int step) {
        if (!folder_) return;
        const auto items = disk_items(*folder_);
        bool enter = e.key == Key::Enter || e.key == Key::Right || k == 'l';
        if (step) disk_list_.move(step);
        if (e.key == Key::Click)
            if (const int i = disk_list_.index_at(e.x, e.y); i >= 0) enter = i == disk_list_.selected, disk_list_.selected = i;
        const Node* node = items.empty() ? nullptr : items[static_cast<std::size_t>(std::clamp(disk_list_.selected, 0, static_cast<int>(items.size()) - 1))].node;
        if (enter && node && node->folder) {
            folder_ = node;
            disk_list_.selected = 0;
        } else if ((e.key == Key::Left || e.key == Key::Backspace || e.key == Key::Esc || k == 'h') && folder_->parent) {
            const Node* from = folder_;
            folder_ = folder_->parent;
            const auto up = disk_items(*folder_);
            disk_list_.selected = static_cast<int>(std::ranges::find(up, from, &DiskItem::node) - up.begin());
        } else if (k == 'o') {
            open_in_desktop(path_of(node && node->folder ? *node : *folder_));
        }
    }

    void clean_event(const Event& e, char k, int step) {
        const auto report = clean_.get();
        if (!report) return;
        const int caches = static_cast<int>(report->caches.size()), total = caches + static_cast<int>(report->look.size());
        if (total == 0) return;
        bool tick = k == ' ' || e.key == Key::Enter;
        if (step) clean_at_ = std::clamp(clean_at_ + step, 0, total - 1);
        if (e.key == Key::Click) {
            if (const int i = cache_list_.index_at(e.x, e.y); i >= 0) clean_at_ = i, tick = true;
            if (const int i = look_list_.index_at(e.x, e.y); i >= 0) clean_at_ = caches + i;
        }
        const auto at = static_cast<std::size_t>(clean_at_);
        if (tick && clean_at_ < caches) {
            const CacheUse& u = report->caches[at];
            if (u.running) notice("Close " + u.cache->name + " first, then press r.");
            else if (!ticked_.erase(u.cache->name)) ticked_.insert(u.cache->name);
        } else if (tick) {
            notice("pc never deletes these. Press o to open the folder and decide yourself.");
        }
        if (k == 'a') {
            const bool any = !ticked_.empty();
            ticked_.clear();
            if (!any)
                for (const auto& u : report->caches)
                    if (!u.running) ticked_.insert(u.cache->name);
        }
        if (k == 'o') {
            std::string path = clean_at_ < caches ? home() + "/" + report->caches[at].cache->folders[0]
                                                  : report->look[at - static_cast<std::size_t>(caches)].path;
            open_in_desktop(clean_at_ < caches ? path : path.substr(0, path.rfind('/')));
        }
        if (k == 'd') ask_clean(*report);
    }

    void ask_clean(const CleanReport& report) {
        if (cleaning_) return;
        std::vector<const Cache*> chosen;
        std::vector<std::string> lines;
        double total = 0;
        for (const auto& u : report.caches) {
            if (!ticked_.contains(u.cache->name)) continue;
            chosen.push_back(u.cache);
            total += static_cast<double>(u.bytes);
            for (const auto& f : u.cache->folders) lines.push_back("everything inside ~/" + f);
        }
        if (chosen.empty()) {
            notice("Tick something with Space first.");
            return;
        }
        lines.push_back("");
        lines.push_back("This cannot be undone.");
        question_ = Question{std::format("Permanently delete {}?", human(total)), lines, "delete", [this, chosen] { clean(chosen); }};
    }

    void clean(const std::vector<const Cache*>& chosen) {
        cleaning_ = true;
        removed_ = 0;
        cleaner_ = std::jthread([this, chosen] {
            std::string problems;
            for (const Cache* c : chosen) {
                const Emptied r = empty_cache(*c, removed_);
                if (!r.refused.empty()) problems += std::format(" Skipped {}: {}.", c->name, r.refused);
                else if (r.failed) problems += std::format(" {} items of {} could not be deleted.", r.failed, c->name);
            }
            std::lock_guard lock(clean_mutex_);
            clean_result_ = std::format("Deleted {} files.{}", removed_.load(), problems);
            Terminal::wake();
        });
    }

    // Runs on the main thread once the deleting thread has left its result.
    void finish_clean() {
        std::string result;
        {
            std::lock_guard lock(clean_mutex_);
            result = std::exchange(clean_result_, {});
        }
        if (result.empty()) return;
        cleaning_ = false;
        ticked_.clear();
        notice(result);
        refresh(CLEAN);
    }

    void repo_event(const Event& e, char k, int step) {
        const auto report = repos_.get();
        if (step) repo_list_.move(step);
        if (e.key == Key::Click)
            if (const int i = repo_list_.index_at(e.x, e.y); i >= 0) repo_list_.selected = i;
        if (k == 'a') all_repos_ = !all_repos_, repo_list_.selected = 0;
        const auto shown = visible_repos(*report);
        if (k == 'o' && !shown.empty())
            open_in_desktop(shown[static_cast<std::size_t>(std::clamp(repo_list_.selected, 0, static_cast<int>(shown.size()) - 1))]->path);
    }

    void history_event(const Event& e, char k) {
        const int last = history_ui_.charts.w - 1;
        if ((e.key == Key::Left || e.key == Key::Right) && last > 0)
            history_ui_.column = std::clamp(history_ui_.column ? *history_ui_.column + (e.key == Key::Left ? -1 : 1) : last, 0, last);
        if (e.key == Key::Esc) history_ui_.column.reset();
        if (k == 's') history_ui_.by_cpu = !history_ui_.by_cpu;
        if (k == 'p') history_ui_.period = static_cast<int>(next_period()), history_ui_.column.reset(), history_until_ = {};
    }

    // ------------------------------------------------------------ state

    Tab tab_ = LIVE;
    bool quit_ = false, repaint_ = false;
    std::array<Rect, TABS> tabs_{};
    std::optional<Question> question_;
    std::string notice_;
    Clock::time_point notice_until_{};

    LiveUi live_ui_;
    std::shared_ptr<const Node> shown_tree_;
    const Node* folder_{};
    List disk_list_, cache_list_, look_list_, repo_list_;
    int clean_at_ = 0;
    std::set<std::string> ticked_;
    bool all_repos_ = false;
    Rect activity_{};
    std::optional<std::int64_t> hovered_;  // the day under the mouse, on the Repos page

    History history_;
    HistoryUi history_ui_;
    Clock::time_point history_until_{};  // when to read it again
    bool recording_ = false;

    Slot<Snapshot> live_;
    Slot<Node> tree_;
    Slot<CleanReport> clean_;
    Slot<RepoReport> repos_;
    Slot<HealthReport> health_;
    Progress scan_progress_;
    std::atomic<bool> cleaning_{};
    std::atomic<std::uint64_t> removed_{};
    std::mutex clean_mutex_;
    std::string clean_result_;

    // Last, so that they are stopped and joined before anything they use goes away.
    std::jthread sampler_, scan_, repo_thread_, health_thread_, cleaner_;
};

}  // namespace

int dashboard() {
    auto d = std::make_unique<Dashboard>();
    return d->run();
}

}  // namespace pc
