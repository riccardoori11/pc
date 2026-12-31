#include "history.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>

#include "base.hpp"
#include "repos.hpp"

namespace fs = std::filesystem;

namespace pc {

namespace {

std::string file_of(std::int64_t day) {
    return std::format("{:%F}.log", std::chrono::sys_days{std::chrono::days{day}});
}

// Tabs and line ends separate the fields, so none may appear inside one.
std::string clean(std::string s) {
    std::ranges::replace_if(s, [](char c) { return static_cast<unsigned char>(c) < ' '; }, ' ');
    return s;
}

template <class T>
bool parse(std::string_view s, T& out, T least, T most) {
    const auto [end, error] = std::from_chars(s.data(), s.data() + s.size(), out);
    return error == std::errc{} && end == s.data() + s.size() && out >= least && out <= most;
}

constexpr std::int64_t LAST_TIME = 1LL << 40;

}  // namespace

std::string history_folder() {
    const char* state = std::getenv("XDG_STATE_HOME");
    return (state && *state == '/' ? std::string(state) : home() + "/.local/state") + "/pc";
}

std::string to_line(const Moment& m) {
    auto line = std::format("m\t{}\t{:.3f}\t{:.3f}\t{:.2f}\t{:.1f}\t{:.0f}\t{:d}", m.when, m.cpu, m.memory, m.battery, m.watts,
                            m.temperature, m.charging);
    for (const auto& a : m.apps) line += std::format("\t{}\t{}\t{:.4f}", clean(a.name), a.ram, a.cpu);
    return line + "\n";
}

std::string to_line(const Warning& w) { return std::format("w\t{}\t{}\t{}\n", w.when, clean(w.title), clean(w.text)); }

void read_line(std::string_view line, History& into) {
    std::vector<std::string_view> f;
    for (std::size_t from = 0;;) {  // unlike split(), keeps empty fields
        const auto tab = line.find('\t', from);
        f.push_back(line.substr(from, tab == line.npos ? tab : tab - from));
        if (tab == line.npos) break;
        from = tab + 1;
    }
    if (f[0] == "w" && f.size() == 4) {
        Warning w{.title = std::string(f[2]), .text = std::string(f[3])};
        if (parse<std::int64_t>(f[1], w.when, 1, LAST_TIME)) into.warnings.push_back(std::move(w));
    }
    if (f[0] != "m" || f.size() < 8 || (f.size() - 8) % 3 != 0) return;
    Moment m;
    int charging = 0;
    if (!parse<std::int64_t>(f[1], m.when, 1, LAST_TIME) || !parse(f[2], m.cpu, 0.0, 1.0) || !parse(f[3], m.memory, 0.0, 1.0) ||
        !parse(f[4], m.battery, -1.0, 2.0) || !parse(f[5], m.watts, 0.0, 1e4) || !parse(f[6], m.temperature, -300.0, 1e4) ||
        !parse(f[7], charging, 0, 1)) return;
    m.charging = charging;
    for (std::size_t i = 8; i < f.size(); i += 3) {
        AppUse a{.name = std::string(f[i])};
        if (!parse<std::uint64_t>(f[i + 1], a.ram, 0, 1ULL << 50) || !parse(f[i + 2], a.cpu, 0.0, 1.1)) return;
        m.apps.push_back(std::move(a));
    }
    into.moments.push_back(std::move(m));
}

bool save_line(std::int64_t when, const std::string& line) {
    const auto folder = history_folder();
    std::error_code error;
    fs::create_directories(fs::path(folder).parent_path(), error);
    mkdir(folder.c_str(), 0700);  // it says which apps you use, so nobody else may look
    const int fd = open((folder + "/" + file_of(day_number(when))).c_str(), O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    const bool ok = write(fd, line.data(), line.size()) == static_cast<ssize_t>(line.size());
    close(fd);
    return ok;
}

History read_history(std::int64_t from, std::int64_t to) {
    History all;
    for (auto day = day_number(from); day <= day_number(to); ++day)
        for (auto line : split(slurp(history_folder() + "/" + file_of(day)), '\n')) read_line(line, all);
    const auto outside = [&](const auto& x) { return x.when < from || x.when > to; };
    std::erase_if(all.moments, outside);
    std::erase_if(all.warnings, outside);
    // The clock can be set back.
    std::ranges::stable_sort(all.moments, {}, &Moment::when);
    std::ranges::stable_sort(all.warnings, {}, &Warning::when);
    return all;
}

void forget_old(std::int64_t now) {
    const auto oldest = file_of(day_number(now) - DAYS_KEPT);
    std::error_code error;
    std::vector<fs::path> old;
    for (const auto& e : fs::directory_iterator(history_folder(), error)) {
        // Only files this program names, like 2026-12-31.log; the names sort by date.
        const auto name = e.path().filename().string();
        bool ours = name.size() == oldest.size() && name.ends_with(".log");
        for (std::size_t i = 0; ours && i < 10; ++i) ours = i == 4 || i == 7 ? name[i] == '-' : name[i] >= '0' && name[i] <= '9';
        if (ours && name < oldest && e.symlink_status(error).type() == fs::file_type::regular) old.push_back(e.path());
    }
    for (const auto& p : old) fs::remove(p, error);
}

}  // namespace pc
