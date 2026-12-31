// Draws each screen. The dashboard and the one-shot reports share these.
#pragma once

#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "canvas.hpp"
#include "disk.hpp"
#include "health.hpp"
#include "history.hpp"
#include "leftovers.hpp"
#include "repos.hpp"
#include "system.hpp"

namespace pc {

// A list that keeps the selected row in view. After drawing, `rows` says where
// the rows ended up, so that clicks can find them.
struct List {
    int selected = 0;  // -1: nothing is highlighted, as in the printed reports
    int count = 0;
    Rect rows{};
    int first = 0;  // index of the row at the top

    void place(const Rect& r, int n);
    void move(int by);
    int index_at(int x, int y) const;  // -1 when the click missed
};

enum class Sort { memory, cpu, graphics, disk };
Sort next_sort(Sort now, const Snapshot& s);
const char* sort_name(Sort sort);

struct LiveUi {
    List list;
    std::set<std::string> open;  // apps showing their processes
    std::string filter, selected_key;
    Sort sort = Sort::memory;
    bool typing = false, map = false;
};
struct LiveRow {
    const App* app{};
    const Process* process{};  // null for the app itself
};
std::vector<LiveRow> live_rows(const Snapshot& s, LiveUi& ui);
void draw_charts(Canvas& c, const Rect& r, const Snapshot& s);  // wants at least 6 rows
void draw_memory_bar(Canvas& c, int x, int y, int w, const Snapshot& s);
void draw_apps(Canvas& c, const Rect& r, const Snapshot& s, LiveUi& ui);
void draw_app_map(Canvas& c, const Rect& r, const Snapshot& s, const std::string& selected = {});

struct DiskItem {
    std::string name;
    std::uint64_t size{}, files{};
    const Node* node{};  // null for the pile of small files
};
std::vector<DiskItem> disk_items(const Node& folder);
void draw_disk_usage(Canvas& c, int x, int y, int w);
void draw_disk_list(Canvas& c, const Rect& r, const Node& folder, List& list);
void draw_disk_map(Canvas& c, const Rect& r, const Node& folder, int selected = -1);

void draw_clean_total(Canvas& c, int x, int y, int w, const CleanReport& report);
void draw_caches(Canvas& c, const Rect& r, const CleanReport& report, List& list, const std::set<std::string>* ticked);
void draw_candidates(Canvas& c, const Rect& r, const CleanReport& report, List& list);

int twins_height(const LeftoverReport& report);
void draw_twins(Canvas& c, const Rect& r, const LeftoverReport& report);
void draw_leftovers(Canvas& c, const Rect& r, const LeftoverReport& report);

// Wants 11 rows. Says how many commits the day under the mouse had.
void draw_activity(Canvas& c, const Rect& r, const RepoReport& report, std::optional<std::int64_t> hovered = {});
std::optional<std::int64_t> activity_day_at(const Rect& r, int x, int y);  // a day_number()
void draw_repos(Canvas& c, const Rect& r, const std::vector<const Repo*>& repos, List& list);
void draw_repo_detail(Canvas& c, const Rect& r, const Repo& repo);

struct HistoryUi {
    int period = 1;  // which of history_periods()
    std::int64_t from{}, to{};
    bool by_cpu = false;
    std::optional<int> column{};  // the moment being looked at
    Rect charts{};                // where the columns are, after drawing
};
struct Period {
    const char *name, *title;
    std::int64_t seconds;
};
std::span<const Period> history_periods();
void draw_history(Canvas& c, const Rect& r, const History& h, HistoryUi& ui, bool recording);

int checks_height(const HealthReport& report);
void draw_checks(Canvas& c, const Rect& r, const HealthReport& report);
void draw_crashes(Canvas& c, const Rect& r, const HealthReport& report);
void draw_battery(Canvas& c, const Rect& r, const Battery& b);

}  // namespace pc
