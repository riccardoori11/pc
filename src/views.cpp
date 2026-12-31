#include "views.hpp"

#include <sys/statvfs.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <ctime>
#include <format>
#include <map>

namespace pc {

namespace {

constexpr std::array PALETTE{color::blue, color::orange, color::green, color::purple, color::cyan,
                             color::pink, color::yellow, color::teal,  color::red};

double d(std::uint64_t v) { return static_cast<double>(v); }
Style ink(Rgb c, bool bold = false) { return {.fg = c, .bold = bold}; }

// Each app keeps its colour for as long as pc runs.
Rgb app_color(const std::string& name) {
    static std::map<std::string, std::size_t> given;
    if (name == SYSTEM_APP) return color::dim;
    return PALETTE[given.try_emplace(name, given.size()).first->second % PALETTE.size()];
}

Rgb nth_color(std::size_t i) { return PALETTE[i % PALETTE.size()]; }

void highlight(Canvas& c, const List& list, int index, int y) {
    if (index == list.selected) c.fill({list.rows.x - 1, y, list.rows.w + 2, 1}, color::select);
}

void scroll_hint(Canvas& c, const Rect& box, const List& list) {
    if (list.selected < 0 || list.count <= list.rows.h || list.rows.h < 1) return;
    const int length = std::max(1, list.rows.h * list.rows.h / list.count);
    const int at = (list.rows.h - length) * list.first / std::max(1, list.count - list.rows.h);
    for (int i = 0; i < length; ++i) c.put(box.x + box.w - 1, list.rows.y + at + i, U'┃', ink(color::blue));
}

}  // namespace

void List::place(const Rect& r, int n) {
    rows = r;
    rows.h = std::max(0, r.h);
    count = n;
    if (selected >= 0) selected = std::clamp(selected, 0, std::max(0, n - 1));
    first = std::clamp(selected - rows.h / 2, 0, std::max(0, n - rows.h));
}

void List::move(int by) { selected = std::clamp(selected + by, 0, std::max(0, count - 1)); }

int List::index_at(int x, int y) const {
    const int i = first + y - rows.y;
    return rows.has(x, y) && i < count ? i : -1;
}

// ---------------------------------------------------------------- live

void draw_memory_bar(Canvas& c, int x, int y, int w, const Snapshot& s) {
    const double total = std::max(1.0, d(s.mem_total));
    const double used = d(s.mem_used()) / total, cache = d(s.mem_available - std::min(s.mem_available, s.mem_free)) / total;
    const std::array<std::pair<double, Rgb>, 2> parts{{{used, heat(used)}, {cache, mix(color::blue, color::black, 0.55)}}};
    c.stacked(x, y, w, parts);
}

namespace {

std::vector<double> list_of(const std::deque<double>& h) { return {h.begin(), h.end()}; }

void draw_processor(Canvas& c, const Rect& r, const Snapshot& s) {
    std::string right;
    if (s.clock > 0) right = std::format("{:.1f} GHz", s.clock / 1e9);
    if (s.temperature > 0) right += std::format("{}{:.0f}°C", right.empty() ? "" : "  ", s.temperature);
    c.box(r, std::format("Processor {:.0f}%", s.cpu * 100), right, heat(s.cpu));
    const Rect in = r.inner();
    const int cores = static_cast<int>(s.cores.size());
    const int core_width = in.w >= cores * 2 + 24 ? cores * 2 : 0;
    c.area({in.x, in.y, in.w - core_width - (core_width ? 1 : 0), in.h}, list_of(s.cpu_history), color::green, color::red);
    for (int i = 0; i * 2 < core_width; ++i) {
        const double v[] = {s.cores[static_cast<std::size_t>(i)]};
        c.area({in.x + in.w - core_width + i * 2 + 1, in.y, 1, in.h}, v, color::teal, color::red);
    }
}

void draw_memory(Canvas& c, const Rect& r, const Snapshot& s) {
    const double total = std::max(1.0, d(s.mem_total)), used = d(s.mem_used());
    c.box(r, std::format("Memory {:.0f}%", used / total * 100), std::format("{} free to use", human(d(s.mem_available))),
          heat(used / total));
    const Rect in = r.inner();
    const int legend = in.h >= 5 ? 2 : in.h >= 3 ? 1 : 0;
    c.area({in.x, in.y, in.w, in.h - legend}, list_of(s.mem_history), color::blue, color::purple);
    if (legend) draw_memory_bar(c, in.x, in.y + in.h - legend, in.w, s);
    if (legend == 2) {
        const int y = in.y + in.h - 1;
        int x = in.x + c.text(in.x, y, "■ ", ink(heat(used / total)));
        x += c.text(x, y, "apps " + human(used), ink(color::dim));
        x += c.text(x, y, "  ■ ", ink(mix(color::blue, color::black, 0.55)));
        x += c.text(x, y, "cache", ink(color::dim));
        const auto swap = "swap " + human(d(s.swap_used));
        if (x + text_width(swap) + 2 < in.x + in.w) c.text_right(in.x + in.w, y, swap, ink(color::dim));
    }
}

// Speeds in and out, one chart above the other.
void draw_flow(Canvas& c, const Rect& in, const std::deque<double>& above, const std::deque<double>& below) {
    const int upper = (in.h + 1) / 2;
    auto scaled = [](const std::deque<double>& h) {
        auto v = list_of(h);
        if (v.size() > 200) v.erase(v.begin(), v.end() - 200);
        const double top = std::max(100e3, v.empty() ? 0 : *std::ranges::max_element(v));
        for (double& x : v) x = std::sqrt(x / top);  // so small traffic stays visible
        return v;
    };
    c.area({in.x, in.y, in.w, upper}, scaled(above), color::blue, color::cyan);
    c.area({in.x, in.y + upper, in.w, in.h - upper}, scaled(below), color::purple, color::pink);
}

std::string graphics_title(const Snapshot& s) { return std::format("Graphics {:.0f}%", s.gpu * 100); }
std::string disk_title(const Snapshot& s) { return std::format("Disk {:.0f}%", s.disk_busy * 100); }
std::string disk_speed(const Snapshot& s) { return std::format("read {}/s  write {}/s", human(s.disk_read), human(s.disk_written)); }
std::string network_speed(const Snapshot& s) { return std::format("↓ {}/s  ↑ {}/s", human(s.down), human(s.up)); }

}  // namespace

void draw_charts(Canvas& c, const Rect& r, const Snapshot& s) {
    const bool gpu = s.gpu >= 0;
    if (r.w >= 165) {  // room for everything
        const int graphics = gpu ? r.w * 13 / 100 : 0, wide = (r.w - graphics) / 4;
        int x = r.x;
        auto next = [&](int w) { x += w; return Rect{x - w, r.y, w, r.h}; };
        draw_processor(c, next(wide), s);
        draw_memory(c, next(wide), s);
        if (gpu) {
            const Rect box = next(graphics);
            c.box(box, graphics_title(s), "", heat(s.gpu));
            c.area(box.inner(), list_of(s.gpu_history), color::teal, color::orange);
        }
        const Rect disk = next(wide), net = next(r.x + r.w - x);
        c.box(disk, disk_title(s), disk_speed(s), heat(s.disk_busy));
        draw_flow(c, disk.inner(), s.read_history, s.write_history);
        c.box(net, "Network", network_speed(s), color::cyan);
        draw_flow(c, net.inner(), s.down_history, s.up_history);
        return;
    }
    // Otherwise the rest goes on one line below the charts.
    const int boxes = r.w >= 105 ? 3 : 2, wide = r.w / boxes, h = r.h - 1;
    draw_processor(c, {r.x, r.y, wide, h}, s);
    draw_memory(c, {r.x + wide, r.y, boxes == 2 ? r.w - wide : wide, h}, s);
    if (boxes == 3) {
        const Rect net{r.x + wide * 2, r.y, r.w - wide * 2, h};
        c.box(net, "Network", network_speed(s), color::cyan);
        draw_flow(c, net.inner(), s.down_history, s.up_history);
    }
    int x = r.x + 2;
    auto say = [&](const std::string& title, const std::string& detail, Rgb hue) {
        if (x + text_width(title) > r.x + r.w - 1) return;
        x += c.text(x, r.y + h, title, ink(hue, true)) + 2;
        if (x + text_width(detail) <= r.x + r.w - 1 && !detail.empty()) x += c.text(x, r.y + h, detail, ink(color::dim)) + 2;
        x += 1;
    };
    if (gpu) say(graphics_title(s), "", heat(s.gpu));
    say(disk_title(s), disk_speed(s), heat(s.disk_busy));
    if (boxes < 3 && x + text_width("Network  " + network_speed(s)) < r.x + r.w) say("Network", network_speed(s), color::cyan);
}

Sort next_sort(Sort now, const Snapshot& s) {
    switch (now) {
        case Sort::memory: return Sort::cpu;
        case Sort::cpu: return s.gpu >= 0 ? Sort::graphics : Sort::disk;
        case Sort::graphics: return Sort::disk;
        default: return Sort::memory;
    }
}

const char* sort_name(Sort sort) {
    switch (sort) {
        case Sort::cpu: return "by processor";
        case Sort::graphics: return "by graphics";
        case Sort::disk: return "by disk activity";
        default: return "by memory";
    }
}

std::vector<LiveRow> live_rows(const Snapshot& s, LiveUi& ui) {
    std::vector<const App*> apps;
    for (const auto& a : s.apps)
        if (contains_nocase(a.name, ui.filter)) apps.push_back(&a);
    if (ui.sort != Sort::memory)  // rounded, so that apps doing nothing stay in order of memory
        std::ranges::stable_sort(apps, std::greater{}, [&ui](const App* a) {
            return std::lround(ui.sort == Sort::cpu ? a->cpu * 1000 : ui.sort == Sort::graphics ? a->gpu * 1000 : a->disk / 1000);
        });
    std::vector<LiveRow> rows;
    for (const App* a : apps) {
        rows.push_back({a, nullptr});
        if (ui.open.contains(a->name))
            for (const auto& p : a->processes) rows.push_back({a, &p});
    }
    // Rows move as numbers change; stay on the same app rather than the same line.
    if (!ui.selected_key.empty() && ui.list.selected >= 0)
        for (std::size_t i = 0; i < rows.size(); ++i)
            if (rows[i].app->name + (rows[i].process ? std::format(":{}", rows[i].process->pid) : "") == ui.selected_key)
                ui.list.selected = static_cast<int>(i);
    return rows;
}

void draw_apps(Canvas& c, const Rect& r, const Snapshot& s, LiveUi& ui) {
    std::string title = "Apps";
    if (ui.typing || !ui.filter.empty()) title += " matching \"" + ui.filter + (ui.typing ? "▏" : "") + "\"";
    c.box(r, title, sort_name(ui.sort));
    const Rect in = r.inner();
    const auto rows = live_rows(s, ui);
    ui.list.place({in.x, in.y + 1, in.w, in.h - 1}, static_cast<int>(rows.size()));

    const bool swap = in.w >= 58, spark = in.w >= 88, change = in.w >= 74, count = in.w >= 50;
    const bool gpu = s.gpu >= 0 && (in.w >= 96 || ui.sort == Sort::graphics), disk = in.w >= 106 || ui.sort == Sort::disk;
    int x = in.x + in.w;  // columns are placed from the right
    auto column = [&x](bool show, int w) { int right = x; if (show) x -= w; return right; };
    const int count_at = column(count, 7), change_at = column(change, 10);
    const int disk_at = column(disk, 10), gpu_at = column(gpu, 7), cpu_at = column(true, 6);
    const int spark_at = column(spark, 13), swap_at = column(swap, 9), ram_at = column(true, 9);
    const int name_w = std::clamp((x - in.x) / 2, 12, 34), bar_w = x - in.x - name_w - 1;

    const Style head = ink(color::dim);
    c.text(in.x, in.y, "APP", head);
    c.text_right(ram_at, in.y, "MEMORY", head);
    if (swap) c.text_right(swap_at, in.y, "SWAP", head);
    c.text_right(cpu_at, in.y, "CPU", head);
    if (gpu) c.text_right(gpu_at, in.y, "GPU", head);
    if (disk) c.text_right(disk_at, in.y, "DISK/s", head);
    if (change) c.text_right(change_at, in.y, "CHANGE", head);
    if (count) c.text_right(count_at, in.y, "PROCS", head);
    if (rows.empty()) c.text(in.x, in.y + 2, "Nothing matches.", head);

    double top = 1, top_cpu = 0.02;
    for (const auto& a : s.apps) top = std::max(top, d(a.ram + a.swap)), top_cpu = std::max(top_cpu, a.cpu);
    for (int i = ui.list.first; i < std::min(ui.list.count, ui.list.first + ui.list.rows.h); ++i) {
        const auto [app, p] = rows[static_cast<std::size_t>(i)];
        const int y = ui.list.rows.y + i - ui.list.first;
        highlight(c, ui.list, i, y);
        const Rgb hue = app_color(app->name);
        const std::uint64_t ram = p ? p->ram : app->ram, swapped = p ? p->swap : app->swap;
        const double cpu = p ? p->cpu : app->cpu;
        if (p) {
            const bool last = i + 1 == static_cast<int>(rows.size()) || !rows[static_cast<std::size_t>(i + 1)].process;
            c.text(in.x + 1, y, last ? "└" : "├", ink(color::line));
            // Firefox names its processes well; most others say more in their command.
            const std::string& what = p->command.empty() || app->name == "firefox" ? p->name : p->command;
            c.text(in.x + 3, y, std::format("{} · {} · {}", p->pid, human_age(p->age), what), ink(color::dim),
                   name_w + std::max(0, bar_w) - 3);
        } else {
            c.text(in.x, y, ui.open.contains(app->name) ? "▾" : "▸", ink(hue));
            c.text(in.x + 2, y, app->name, ink(color::text, true), name_w - 3);
            if (bar_w >= 4) c.bar(in.x + name_w, y, bar_w, d(ram + swapped) / top, hue, {});
        }
        c.text_right(ram_at, y, human(d(ram)), ink(p ? color::dim : color::text));
        if (swap) c.text_right(swap_at, y, swapped >= 1 << 20 ? human(d(swapped)) : "·", ink(color::dim));
        if (spark && !p) c.sparkline(spark_at - 12, y, 12, app->cpu_history, top_cpu, hue);
        c.text_right(cpu_at, y, cpu < 0.0005 ? "·" : std::format("{:.1f}%", cpu * 100),
                     ink(cpu < 0.0005 ? color::dim : heat(cpu * 3)));
        const bool secret = app->name == SYSTEM_APP;  // not readable, which is not the same as nothing
        const double graphics = p ? p->gpu : app->gpu, flow = p ? p->disk : app->disk;
        if (gpu)
            c.text_right(gpu_at, y, secret ? "?" : graphics < 0.0005 ? "·" : std::format("{:.1f}%", graphics * 100),
                         ink(secret || graphics < 0.0005 ? color::dim : heat(graphics)));
        if (disk)
            c.text_right(disk_at, y, secret ? "?" : flow < 1000 ? "·" : human(flow),
                         ink(secret || flow < 1000 ? color::dim : heat(flow / 100e6)));
        if (change && !p) {
            const double by = static_cast<double>(app->change);
            const bool moved = std::abs(by) >= 1 << 20;
            c.text_right(change_at, y, moved ? (by > 0 ? "+" : "-") + human(std::abs(by)) : "·",
                         ink(!moved ? color::dim : by > 0 ? color::orange : color::green));
        }
        if (count && !p) c.text_right(count_at, y, std::to_string(app->processes.size()), ink(color::dim));
    }
    scroll_hint(c, r, ui.list);
}

void draw_app_map(Canvas& c, const Rect& r, const Snapshot& s, const std::string& selected) {
    std::vector<Tile> tiles;
    double rest = 0, total = 0;
    for (const auto& a : s.apps) total += d(a.ram + a.swap);
    for (const auto& a : s.apps) {
        const double v = d(a.ram + a.swap);
        if (v < total * 0.006) rest += v;
        else tiles.push_back({a.name, human(v), v, app_color(a.name), a.name == selected});
    }
    if (rest > 0) tiles.push_back({"everything else", human(rest), rest, color::dim, false});
    std::ranges::stable_sort(tiles, std::greater{}, &Tile::value);
    treemap(c, r, tiles);
}

// ---------------------------------------------------------------- disk

std::vector<DiskItem> disk_items(const Node& folder) {
    std::vector<DiskItem> items;
    for (const auto& n : folder.children) items.push_back({n->name + (n->folder ? "/" : ""), n->size, n->files, n.get()});
    if (folder.small_files)
        items.push_back({std::format("{} small file{}", folder.small_files, folder.small_files == 1 ? "" : "s"),
                         folder.small_size, folder.small_files, nullptr});
    std::ranges::stable_sort(items, std::greater{}, &DiskItem::size);
    return items;
}

void draw_disk_usage(Canvas& c, int x, int y, int w) {
    struct statvfs s{};
    if (statvfs(home().c_str(), &s) != 0 || !s.f_blocks) return;
    const double unit = static_cast<double>(s.f_frsize), total = static_cast<double>(s.f_blocks) * unit;
    const double left = static_cast<double>(s.f_bavail) * unit, used = (total - left) / total;
    const auto label = std::format("  {} free of {}", human(left), human(total));
    const int bar = std::max(4, w - text_width(label) - 6);
    x += c.text(x, y, "Disk  ", ink(color::blue, true));
    c.bar(x, y, bar, used, heat(used));
    c.text(x + bar, y, label, ink(color::dim));
}

void draw_disk_list(Canvas& c, const Rect& r, const Node& folder, List& list) {
    c.box(r, tilde(path_of(folder)), std::format("{} in {} files", human(d(folder.size)), folder.files));
    const Rect in = r.inner();
    const auto items = disk_items(folder);
    list.place(in, static_cast<int>(items.size()));
    if (items.empty()) c.text(in.x, in.y, "This folder is empty.", ink(color::dim));
    const int name_w = std::clamp(in.w * 45 / 100, 12, 44), bar_w = in.w - name_w - 17;
    for (int i = list.first; i < std::min(list.count, list.first + list.rows.h); ++i) {
        const auto& item = items[static_cast<std::size_t>(i)];
        const int y = in.y + i - list.first;
        highlight(c, list, i, y);
        const bool folder_row = item.node && item.node->folder;
        c.text(in.x, y, item.name, ink(folder_row ? color::text : color::dim, folder_row), name_w - 1);
        const double part = d(item.size) / std::max(1.0, d(folder.size));
        if (bar_w >= 4) c.bar(in.x + name_w, y, bar_w, d(item.size) / std::max(1.0, d(items[0].size)), nth_color(static_cast<std::size_t>(i)), {});
        c.text_right(in.x + in.w - 6, y, human(d(item.size)));
        c.text_right(in.x + in.w, y, part < 0.01 ? "<1%" : std::format("{:.0f}%", part * 100), ink(color::dim));
    }
    scroll_hint(c, r, list);
}

void draw_disk_map(Canvas& c, const Rect& r, const Node& folder, int selected) {
    const auto items = disk_items(folder);
    std::vector<Tile> tiles;
    double rest = 0;
    for (std::size_t i = 0; i < items.size(); ++i) {
        const double v = d(items[i].size);
        if (v < d(folder.size) * 0.004) rest += v;
        else tiles.push_back({items[i].name, human(v), v, nth_color(i), static_cast<int>(i) == selected});
    }
    if (rest > 0) tiles.push_back({"everything else", human(rest), rest, color::dim, false});
    std::ranges::stable_sort(tiles, std::greater{}, &Tile::value);
    treemap(c, r, tiles);
}

// ---------------------------------------------------------------- clean

void draw_clean_total(Canvas& c, int x, int y, int w, const CleanReport& report) {
    std::vector<std::pair<double, Rgb>> parts;
    const double total = std::max(1.0, d(report.total()));
    for (std::size_t i = 0; i < report.caches.size(); ++i) parts.emplace_back(d(report.caches[i].bytes) / total, nth_color(i));
    const auto label = std::format("  {} can go", human(d(report.total())));
    const int bar = std::max(4, w - text_width(label));
    c.stacked(x, y, bar, parts);
    c.text(x + bar, y, label, ink(color::green, true));
}

void draw_caches(Canvas& c, const Rect& r, const CleanReport& report, List& list, const std::set<std::string>* ticked) {
    c.box(r, "Safe to clear", "comes back by itself when needed", color::green);
    const Rect in = r.inner();
    list.place(in, static_cast<int>(report.caches.size()));
    if (report.caches.empty()) c.text(in.x, in.y, "Nothing worth clearing.", ink(color::dim));
    const int tick = ticked ? 4 : 0, name_w = 17, note_w = in.w >= 90 ? 50 : in.w >= 70 ? 20 : 0;
    const int bar_w = in.w - tick - name_w - 10 - note_w;
    const double top = report.caches.empty() ? 1 : d(report.caches[0].bytes);
    for (int i = list.first; i < std::min(list.count, list.first + list.rows.h); ++i) {
        const auto& u = report.caches[static_cast<std::size_t>(i)];
        const int y = in.y + i - list.first;
        const Rgb hue = nth_color(static_cast<std::size_t>(i));
        highlight(c, list, i, y);
        if (ticked) {
            const bool on = ticked->contains(u.cache->name);
            c.text(in.x, y, on ? "[■]" : "[ ]", ink(on ? color::green : color::dim, on));
        }
        c.text(in.x + tick, y, u.cache->name, ink(color::text, true));
        if (bar_w >= 4) c.bar(in.x + tick + name_w, y, bar_w, d(u.bytes) / top, hue, {});
        c.text_right(in.x + tick + name_w + std::max(0, bar_w) + 9, y, human(d(u.bytes)));
        if (note_w) c.text(in.x + in.w - note_w + 1, y, u.running ? "open now, close it first" : u.cache->note,
                           ink(u.running ? color::yellow : color::dim), note_w - 1);
    }
    scroll_hint(c, r, list);
}

void draw_candidates(Canvas& c, const Rect& r, const CleanReport& report, List& list) {
    c.box(r, "Look first", "pc never deletes these", color::yellow);
    const Rect in = r.inner();
    list.place(in, static_cast<int>(report.look.size()));
    if (report.look.empty()) c.text(in.x, in.y, "No big leftovers found.", ink(color::dim));
    const int note_w = in.w >= 70 ? 30 : 0;
    for (int i = list.first; i < std::min(list.count, list.first + list.rows.h); ++i) {
        const auto& item = report.look[static_cast<std::size_t>(i)];
        const int y = in.y + i - list.first;
        highlight(c, list, i, y);
        c.text_right(in.x + 8, y, human(d(item.bytes)), ink(color::yellow));
        c.text(in.x + 10, y, tilde(item.path), {}, in.w - 11 - note_w);
        if (note_w) c.text(in.x + in.w - note_w + 1, y, item.note, ink(color::dim), note_w - 1);
    }
    scroll_hint(c, r, list);
}

// ---------------------------------------------------------------- leftovers

int twins_height(const LeftoverReport& report) {
    std::size_t rows = 0;
    for (const auto& twin : report.twice) rows += 1 + twin.copies.size();
    return static_cast<int>(std::max<std::size_t>(rows, 1)) + 2;
}

void draw_twins(Canvas& c, const Rect& r, const LeftoverReport& report) {
    c.box(r, "Installed twice", report.twice.empty() ? "" : "keep the one you use", report.twice.empty() ? color::green : color::orange);
    const Rect in = r.inner();
    if (report.twice.empty()) c.text(in.x, in.y, "Nothing is installed twice.", ink(color::dim));
    int y = in.y;
    for (const auto& twin : report.twice) {
        c.text(in.x, y++, twin.name, ink(color::text, true), in.w);
        for (const auto& copy : twin.copies) {
            c.text(in.x + 2, y, copy.source, ink(color::blue));
            c.text_right(in.x + 19, y, copy.bytes ? human(d(copy.bytes)) : "");
            c.text(in.x + 21, y, copy.open ? "open now" : copy.never_opened ? "never opened" : copy.used ? "used " + ago(copy.used) : "", ink(copy.open ? color::green : color::dim), 20);
            c.text(in.x + 42, y, copy.remove, ink(color::dim), in.w - 42);
            ++y;
        }
    }
}

void draw_leftovers(Canvas& c, const Rect& r, const LeftoverReport& report) {
    c.box(r, "Left behind by removed apps", report.left.empty() ? "" : human(d(report.total())) + " in total",
          report.left.empty() ? color::green : color::yellow);
    const Rect in = r.inner();
    if (report.left.empty()) c.text(in.x, in.y, "Nothing left behind.", ink(color::dim));
    int name_w = 0;
    for (const auto& l : report.left) name_w = std::max(name_w, text_width(l.name) + 2);
    name_w = std::min(name_w, in.w / 2);
    const int bar_w = in.w - name_w - 10 - 30;
    for (std::size_t i = 0; i < report.left.size(); ++i) {
        const auto& l = report.left[i];
        const int y = in.y + static_cast<int>(i);
        c.text(in.x, y, l.name, ink(color::text, true), name_w - 1);
        if (bar_w >= 4) c.bar(in.x + name_w, y, bar_w, d(l.bytes) / d(report.left[0].bytes), nth_color(i), {});
        const int x = in.x + name_w + std::max(0, bar_w) + 9;
        c.text_right(x, y, human(d(l.bytes)));
        c.text(x + 2, y, l.source, ink(color::blue));
        c.text(x + 11, y, "used " + ago(l.used), ink(color::dim), in.x + in.w - x - 11);
    }
}

// ---------------------------------------------------------------- repos

namespace {

constexpr std::array MONTHS{"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
constexpr std::array WEEKDAYS{"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};

std::tm date_of(std::int64_t day) {
    const std::time_t when = day * 86400;
    std::tm t{};
    gmtime_r(&when, &t);
    return t;
}

// Where each day sits: a column per week, a row per weekday.
struct ActivityGrid {
    std::int64_t today, first;  // first: the Monday at the top left
    int x, y, step, weeks;

    explicit ActivityGrid(const Rect& in) : today{day_number(std::time(nullptr))}, x{in.x + 4}, y{in.y + 1} {
        step = (in.w - 4) / 53 >= 3 ? 3 : 2;
        weeks = std::min(53, (in.w - 4) / step);
        first = today - (today + 3) % 7 - 7 * (weeks - 1);
    }
};

}  // namespace

std::optional<std::int64_t> activity_day_at(const Rect& r, int x, int y) {
    const ActivityGrid g(r.inner());
    if (r.h < 10 || !Rect{g.x, g.y, g.weeks * g.step, 7}.has(x, y)) return {};
    const auto day = g.first + (x - g.x) / g.step * 7 + (y - g.y);
    return day <= g.today ? std::optional(day) : std::nullopt;
}

void draw_activity(Canvas& c, const Rect& r, const RepoReport& report, std::optional<std::int64_t> hovered) {
    c.box(r, "Your commits", std::format("{} in the last year", report.commits), color::green);
    const Rect in = r.inner();
    const ActivityGrid g(in);
    const auto commits_on = [&report](std::int64_t day) {
        const auto it = report.days.find(day);
        return it == report.days.end() ? 0 : it->second;
    };
    int top = 1;
    for (const auto& [day, n] : report.days) top = std::max(top, n);
    auto shade = [top](int n) {
        // Most days have few commits, so spread the low end out.
        return n ? mix(Rgb{24, 74, 60}, Rgb{120, 250, 150}, std::sqrt(static_cast<double>(n) / top)) : color::track;
    };
    int last_month = -1, free_from = 0;
    for (int w = 0; w < g.weeks; ++w) {
        const auto monday = g.first + 7 * w;
        const std::tm t = date_of(monday);
        const int x = g.x + w * g.step;
        if (t.tm_mon != last_month && x >= free_from && x + 3 <= in.x + in.w) {
            c.text(x, in.y, MONTHS[static_cast<std::size_t>(t.tm_mon)], ink(color::dim));
            free_from = x + 5;
            last_month = t.tm_mon;
        }
        for (int day = 0; day < 7 && monday + day <= g.today; ++day) {
            const Rgb hue = monday + day == hovered ? color::yellow : shade(commits_on(monday + day));
            for (int k = 0; k < g.step - 1; ++k) c.put(x + k, g.y + day, U'▆', {.fg = hue});
        }
    }
    if (const int at = g.x + g.weeks * g.step + 4; at + 26 <= in.x + in.w) {
        const std::array<std::pair<const char*, std::string>, 5> facts{{
            {"last 7 days", std::to_string(report.this_week)},
            {"last 30 days", std::to_string(report.this_month)},
            {"current streak", std::format("{}d", report.streak)},
            {"longest streak", std::format("{}d", report.longest_streak)},
            {"busiest day", std::to_string(report.commits ? top : 0)}}};
        for (int i = 0; i < 5; ++i) {
            const auto& [name, value] = facts[static_cast<std::size_t>(i)];
            c.text(at, in.y + 1 + i, name, ink(color::dim));
            c.text_right(at + 24, in.y + 1 + i, value, ink(color::green, true));
        }
    }
    c.text(in.x, in.y + 1, "Mon", ink(color::dim));
    c.text(in.x, in.y + 3, "Wed", ink(color::dim));
    c.text(in.x, in.y + 5, "Fri", ink(color::dim));
    if (const int y = in.y + 8; y < r.y + r.h - 1) {
        int x = g.x + c.text(g.x, y, "less ", ink(color::dim));
        for (double part : {0.0, 0.05, 0.25, 0.55, 1.0})
            x += c.text(x, y, "▆ ", ink(shade(part > 0 ? std::max(1, static_cast<int>(part * top)) : 0)));
        c.text(x, y, "more", ink(color::dim));
    }
    if (!hovered || *hovered < g.first || *hovered > g.today) return;

    // A label just above the day, moved sideways where it would not fit.
    const int n = commits_on(*hovered), at = static_cast<int>(*hovered - g.first);
    const std::tm t = date_of(*hovered);
    const auto count = n ? std::format(" {} commit{}", n, n == 1 ? "" : "s") : std::string(" No commits");
    const auto date = std::format("  {} {} {} {} ", WEEKDAYS[static_cast<std::size_t>(t.tm_wday)], t.tm_mday,
                                  MONTHS[static_cast<std::size_t>(t.tm_mon)], t.tm_year + 1900);
    const int w = text_width(count) + text_width(date), y = g.y + at % 7 - 1;
    int x = std::clamp(g.x + at / 7 * g.step - w / 2 + 1, in.x, std::max(in.x, in.x + in.w - w));
    x += c.text(x, y, count, {.fg = color::black, .bg = color::yellow, .bold = true});
    c.text(x, y, date, {.fg = color::black, .bg = color::yellow});
}

void draw_repos(Canvas& c, const Rect& r, const std::vector<const Repo*>& repos, List& list) {
    const auto risky = std::ranges::count_if(repos, [](const Repo* p) { return p->risk > 0; });
    c.box(r, "Projects", std::format("{} with work only on this computer", risky), color::purple);
    const Rect in = r.inner();
    list.place(in, static_cast<int>(repos.size()));
    if (repos.empty()) c.text(in.x, in.y, "Everything is committed and pushed.", ink(color::green));
    const int spark = in.w >= 84 ? 26 : 0, when_w = in.w >= 56 ? 11 : 0;
    const int name_w = std::clamp((in.w - spark - when_w) * 45 / 100, 14, 36);
    for (int i = list.first; i < std::min(list.count, list.first + list.rows.h); ++i) {
        const Repo& p = *repos[static_cast<std::size_t>(i)];
        const int y = in.y + i - list.first;
        highlight(c, list, i, y);
        const Rgb hue = p.risk >= 3 ? color::red : p.risk ? color::yellow : color::green;
        c.text(in.x, y, "●", ink(hue));
        c.text(in.x + 2, y, tilde(p.path), ink(color::text, true), name_w - 3);
        int x = in.x + name_w;
        if (when_w) c.text(x, y, p.last ? ago(p.last) : "no commits", ink(color::dim));
        x += when_w;
        if (spark && !p.weeks.empty())
            c.sparkline(x, y, spark - 2, p.weeks, std::max(1.0, *std::ranges::max_element(p.weeks)), color::green);
        x += spark;
        std::string problems;
        for (const auto& s : p.problems) problems += (problems.empty() ? "" : ", ") + s;
        c.text(x, y, problems.empty() ? "all backed up" : problems, ink(hue), in.x + in.w - x);
    }
    scroll_hint(c, r, list);
}

void draw_repo_detail(Canvas& c, const Rect& r, const Repo& repo) {
    c.box(r, tilde(repo.path), repo.branch, color::cyan);
    const Rect in = r.inner();
    int y = in.y;
    const int end = in.y + in.h;
    auto section = [&](const char* title, const std::vector<std::string>& lines, Rgb hue) {
        if (lines.empty() || y >= end) return;
        c.text(in.x, y++, title, ink(hue, true));
        for (std::size_t i = 0; i < lines.size() && y < end; ++i) {
            if (y == end - 1 && i + 1 < lines.size()) {
                c.text(in.x + 2, y++, std::format("and {} more", lines.size() - i), ink(color::dim));
                break;
            }
            c.text(in.x + 2, y++, lines[i], ink(color::text), in.w - 2);
        }
        ++y;
    };
    section("Commits not pushed", repo.unpushed, color::red);
    section("Files not committed", repo.changed, color::yellow);
    if (y == in.y) c.text(in.x, y, repo.problems.empty() ? "Nothing to do here." : repo.problems[0], ink(color::dim), in.w);
}

// ---------------------------------------------------------------- history

std::span<const Period> history_periods() {
    static constexpr std::array<Period, 3> all{{{"hour", "the last hour", 3600}, {"day", "the last 24 hours", 86400}, {"week", "the last 7 days", 7 * 86400}}};
    return all;
}

namespace {

std::string clock_time(std::int64_t when, bool with_day) {
    const std::time_t t = when;
    std::tm at{};
    localtime_r(&t, &at);
    return (with_day ? std::format("{} ", WEEKDAYS[static_cast<std::size_t>(at.tm_wday)]) : "") + std::format("{:02}:{:02}", at.tm_hour, at.tm_min);
}

// The minutes that each column stands for. A column narrower than a minute shows the one it is in.
std::vector<std::span<const Moment>> into_columns(const History& h, const HistoryUi& ui, int w) {
    std::vector<std::span<const Moment>> out;
    const std::span all(h.moments);
    auto start_of = [&](int i) { return ui.from + (ui.to - ui.from) * i / w; };
    auto first_after = [&](std::int64_t t) {
        return static_cast<std::size_t>(std::ranges::upper_bound(all, t, {}, &Moment::when) - all.begin());
    };
    for (int i = 0; i < w; ++i) {
        const auto a = first_after(start_of(i)), b = first_after(start_of(i + 1));
        if (a < b) out.push_back(all.subspan(a, b - a));
        else if (a < all.size() && all[a].when - 75 < start_of(i + 1)) out.push_back(all.subspan(a, 1));
        else out.emplace_back();
    }
    return out;
}

}  // namespace

void draw_history(Canvas& c, const Rect& r, const History& h, HistoryUi& ui, bool recording) {
    const Period& period = history_periods()[static_cast<std::size_t>(ui.period)];
    const bool week = period.seconds > 86400;
    if (h.moments.empty()) {
        ui.charts = {};
        c.box(r, "History", period.title, color::cyan);
        const Rect in = r.inner();
        c.text(in.x, in.y, std::format("Nothing was recorded in {}.", period.title), {}, in.w);
        c.text(in.x, in.y + 1, recording ? "Recording is on. The first minute appears here soon."
                                         : "To record in the background and get warnings, run: pc watch on", ink(color::dim), in.w);
        return;
    }

    // One chart above the other, sharing one line of times.
    const bool battery = std::ranges::any_of(h.moments, [](const Moment& m) { return m.battery >= 0; });
    const int wanted = battery ? 3 : 2, tall = std::clamp((r.h * 6 / 10 - 1) / wanted, 3, 9);
    const int charts = std::clamp((r.h - 6) / tall, 1, wanted);
    const Rect in = Rect{r.x, r.y, r.w, tall}.inner();
    ui.charts = {in.x, r.y, in.w, charts * tall};
    if (ui.column && *ui.column >= in.w) ui.column.reset();
    const auto columns = into_columns(h, ui, in.w);
    const auto minutes = ui.column ? columns[static_cast<std::size_t>(*ui.column)] : std::span<const Moment>(h.moments);

    auto most = [](std::span<const Moment> m, double Moment::* what) {
        return m.empty() ? -1 : (*std::ranges::max_element(m, {}, what)).*what;
    };
    auto average = [](std::span<const Moment> m, double Moment::* what) {
        double sum = 0;
        for (const auto& one : m) sum += one.*what;
        return m.empty() ? -1 : sum / static_cast<double>(m.size());
    };
    auto last = [](std::span<const Moment> m, double Moment::* what) { return m.empty() ? -1 : m.back().*what; };
    auto chart = [&](int i, const std::string& title, const std::string& right, Rgb accent, Rgb low, Rgb high, auto value) {
        if (i >= charts) return;
        const Rect box{r.x, r.y + i * tall, r.w, tall};
        c.box(box, title, right, accent);
        std::vector<double> values;
        for (const auto& m : columns) values.push_back(value(m));
        const Rect inside = box.inner();
        c.area(inside, values, low, high);
        if (ui.column) {
            const Rect one{inside.x + *ui.column, inside.y, 1, inside.h};
            c.fill(one, color::select);
            const double v[] = {values[static_cast<std::size_t>(*ui.column)]};
            c.area(one, v, color::yellow, color::yellow);
        }
    };
    const auto percent = [](double v) { return v < 0 ? std::string("not recorded") : std::format("{:.0f}%", v * 100); };
    const double memory = most(minutes, &Moment::memory), cpu = average(minutes, &Moment::cpu), hot = most(minutes, &Moment::temperature);
    std::string when_where = ui.column ? "" : period.title;
    if (r.w < 100 && !ui.column && !h.warnings.empty())  // too narrow for the list below
        when_where += std::format(", {} warning{}", h.warnings.size(), h.warnings.size() == 1 ? "" : "s");
    chart(0, (ui.column || memory < 0 ? "Memory " : "Memory up to ") + percent(memory), when_where, memory < 0 ? color::dim : heat(memory),
          color::blue, color::purple, [&](auto m) { return most(m, &Moment::memory); });
    chart(1, (ui.column || cpu < 0 ? "Processor " : "Processor on average ") + percent(cpu), hot > 0 ? std::format("up to {:.0f}°C", hot) : "",
          cpu < 0 ? color::dim : heat(cpu), color::green, color::red, [&](auto m) { return average(m, &Moment::cpu); });
    if (battery) {
        const double level = last(minutes, &Moment::battery), watts = average(minutes, &Moment::watts);
        const bool charging = !minutes.empty() && minutes.back().charging;
        chart(2, (ui.column ? "Battery " : "Battery last at ") + percent(level), !ui.column || watts < 0.5 ? "" : std::format("{} {:.0f} W", charging ? "charging at" : "using", watts),
              level < 0 ? color::dim : heat(1 - level), color::teal, color::green, [&](auto m) { return last(m, &Moment::battery); });
    }

    // Times below the charts, and a mark on the moment being looked at.
    const int line = r.y + charts * tall;
    const std::int64_t step = week ? 86400 : period.seconds > 3600 ? 3 * 3600 : 600;
    const std::time_t end = ui.to;
    std::tm local{};
    localtime_r(&end, &local);
    int free_from = in.x;
    for (auto t = (ui.from + local.tm_gmtoff) / step * step + step - local.tm_gmtoff; t < ui.to; t += step) {
        const int x = in.x + static_cast<int>((t - ui.from) * in.w / (ui.to - ui.from));
        const auto label = week ? clock_time(t, true).substr(0, 3) : clock_time(t, false);
        if (x < free_from || x + text_width(label) > in.x + in.w) continue;
        c.text(x, line, label, ink(color::dim));
        free_from = x + text_width(label) + 2;
    }
    // Just after the start of a column belongs to it, so name its end, like the recorder does.
    const auto when = !minutes.empty() ? minutes.back().when : ui.from + (ui.to - ui.from) * (ui.column.value_or(0) + 1) / in.w;
    if (ui.column) {
        const auto label = " " + clock_time(when, week) + " ";
        const int x = std::clamp(in.x + *ui.column - text_width(label) / 2, in.x, std::max(in.x, in.x + in.w - text_width(label)));
        c.text(x, line, label, {.fg = color::black, .bg = color::yellow, .bold = true});
    }

    // Who was responsible, and what pc warned about.
    const Rect rest{r.x, line + 1, r.w, r.y + r.h - line - 1};
    if (rest.h < 3) return;
    const int side = r.w >= 100 ? r.w * 45 / 100 : 0;
    std::map<std::string, AppUse> apps;
    for (const Moment& m : minutes)
        for (const AppUse& a : m.apps) {
            AppUse& u = apps[a.name];
            u.name = a.name, u.ram = std::max(u.ram, a.ram), u.cpu += a.cpu / static_cast<double>(minutes.size());
        }
    std::vector<AppUse> sorted;
    for (auto& [name, a] : apps) sorted.push_back(std::move(a));
    std::ranges::stable_sort(sorted, [&ui](const AppUse& a, const AppUse& b) { return ui.by_cpu ? a.cpu > b.cpu : a.ram > b.ram; });

    const Rect box{rest.x, rest.y, rest.w - side, rest.h};
    c.box(box, ui.column ? "Apps at " + clock_time(when, week) : std::format("Apps over {}", period.title), ui.by_cpu ? "by processor" : "by memory");
    const Rect a = box.inner();
    const int cpu_at = a.x + a.w, ram_at = cpu_at - 11, name_w = std::clamp(a.w / 3, 12, 34), bar_w = ram_at - 10 - a.x - name_w;
    c.text_right(ram_at, a.y, ui.column ? "MEMORY" : "MOST MEM", ink(color::dim));
    c.text_right(cpu_at, a.y, ui.column ? "CPU" : "AVG CPU", ink(color::dim));
    c.text(a.x, a.y, "APP", ink(color::dim));
    if (sorted.empty()) c.text(a.x, a.y + 1, "Not recorded: the computer was off, asleep, or pc was not recording.", ink(color::dim), a.w);
    for (int i = 0; i < std::min(static_cast<int>(sorted.size()), a.h - 1); ++i) {
        const AppUse& u = sorted[static_cast<std::size_t>(i)];
        const int y = a.y + 1 + i;
        const double part = ui.by_cpu ? u.cpu / std::max(1e-9, sorted[0].cpu) : d(u.ram) / std::max(1.0, d(sorted[0].ram));
        c.text(a.x, y, u.name, ink(color::text, true), name_w - 1);
        if (bar_w >= 4) c.bar(a.x + name_w, y, bar_w, part, app_color(u.name), {});
        c.text_right(ram_at, y, human(d(u.ram)));
        c.text_right(cpu_at, y, u.cpu < 0.0005 ? "·" : std::format("{:.1f}%", u.cpu * 100), ink(u.cpu < 0.0005 ? color::dim : heat(u.cpu * 3)));
    }
    if (!side) return;
    const Rect warned{rest.x + rest.w - side, rest.y, side, rest.h};
    c.box(warned, "Warnings", recording ? "recording" : "not recording now", h.warnings.empty() ? color::green : color::orange);
    const Rect w = warned.inner();
    if (h.warnings.empty()) c.text(w.x, w.y, std::format("None in {}.", period.title), ink(color::dim), w.w);
    for (int i = 0, y = w.y; i < static_cast<int>(h.warnings.size()) && y < w.y + w.h; ++i, ++y) {
        const Warning& one = h.warnings[h.warnings.size() - 1 - static_cast<std::size_t>(i)];
        const int x = w.x + c.text(w.x, y, clock_time(one.when, period.seconds > 3600), ink(color::dim)) + 2;
        c.text(x, y, one.title, ink(color::orange, true), w.x + w.w - x);
        std::string row;
        for (auto word : words(one.text)) {
            if (!row.empty() && text_width(row) + 1 + text_width(word) > w.x + w.w - x) {
                if (++y < w.y + w.h) c.text(x, y, row, ink(color::dim));
                row.clear();
            }
            row += (row.empty() ? "" : " ") + std::string(word);
        }
        if (++y < w.y + w.h) c.text(x, y, row, ink(color::dim), w.x + w.w - x);
    }
}

// ---------------------------------------------------------------- health

int checks_height(const HealthReport& report) {
    int n = 2;
    for (const auto& c : report.checks) n += c.advice.empty() ? 1 : 2;
    return n;
}

void draw_checks(Canvas& c, const Rect& r, const HealthReport& report) {
    c.box(r, "Checks");
    const Rect in = r.inner();
    int y = in.y;
    const int end = in.y + in.h;
    // Short of space, keep every result and drop the advice.
    const bool advice = checks_height(report) <= r.h;
    for (const auto& k : report.checks) {
        if (y >= end) break;
        const auto [hue, label] = k.mark == Mark::Ok     ? std::pair{color::green, "  OK  "}
                                  : k.mark == Mark::Look ? std::pair{color::yellow, " LOOK "}
                                  : k.mark == Mark::Bad  ? std::pair{color::red, " BAD  "}
                                                         : std::pair{color::dim, "  ?   "};
        c.text(in.x, y, label, {.fg = color::black, .bg = hue, .bold = true});
        c.text(in.x + 8, y, k.name, ink(color::text, true));
        c.text(in.x + 24, y++, k.text, {}, in.w - 24);
        if (advice && !k.advice.empty()) c.text(in.x + 24, y++, "→ " + k.advice, ink(color::dim), in.w - 24);
    }
}

void draw_crashes(Canvas& c, const Rect& r, const HealthReport& report) {
    auto chart = [&c](const Rect& b, const char* title, std::span<const int> days, Rgb hue, const std::string& note) {
        int sum = 0, top = 0;
        for (int n : days) sum += n, top = std::max(top, n);
        c.box(b, title, std::format("{} in 30 days", sum), hue);
        const Rect in = b.inner();
        c.columns({in.x, in.y, in.w, in.h - 2}, days, hue);
        c.text(in.x, in.y + in.h - 2, "30 days ago", ink(color::dim));
        const int end = in.x + std::max(1, in.w / HealthReport::DAYS) * HealthReport::DAYS;
        c.text_right(std::max(end, in.x + 17), in.y + in.h - 2, "today", ink(color::dim));
        c.text(in.x, in.y + in.h - 1, note.empty() ? std::format("worst day: {}", top) : note, ink(color::dim), in.w);
    };
    std::string names;
    for (std::size_t i = 0; i < std::min<std::size_t>(report.crashing.size(), 5); ++i)
        names += std::format("{}{} {}x", i ? ", " : "", report.crashing[i].first, report.crashing[i].second);
    const int half = r.w / 2;
    chart({r.x, r.y, half, r.h}, "Installed programs crashing", report.installed, color::red, names);
    chart({r.x + half, r.y, r.w - half, r.h}, "Your own builds crashing", report.own, color::blue, "");
}

void draw_battery(Canvas& c, const Rect& r, const Battery& b) {
    c.box(r, "Battery", b.present ? std::format("{} charge cycles", b.cycles) : "", color::teal);
    const Rect in = r.inner();
    if (!b.present) {
        c.text(in.x, in.y, "No battery.", ink(color::dim));
        return;
    }
    const int bar = in.w - 14;
    c.text(in.x, in.y, "Charge", ink(color::dim));
    c.bar(in.x + 8, in.y, bar, b.level, heat(1 - b.level));
    c.text_right(in.x + in.w, in.y, std::format("{:.0f}%", b.level * 100));
    c.text(in.x, in.y + 1, "Health", ink(color::dim));
    c.bar(in.x + 8, in.y + 1, bar, b.health, b.health < 0.6 ? color::red : b.health < 0.75 ? color::yellow : color::teal);
    c.text_right(in.x + in.w, in.y + 1, std::format("{:.0f}%", b.health * 100));
    if (in.h < 3) return;
    std::string status = b.charging ? "charging" : b.full ? "plugged in" : "on battery";
    if (b.watts >= 0.5) status += std::format(" {} {:.0f} W", b.charging ? "at" : "using", b.watts);
    if (b.hours_left > 0) status += std::format(", {} {}", human_age(b.hours_left * 3600), b.charging ? "until full" : "left");
    c.text(in.x, in.y + 2, status + ". Health is how much it can hold compared with new.", ink(color::dim), in.w);
}

}  // namespace pc
