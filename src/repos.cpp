#include "repos.hpp"

#include <algorithm>
#include <atomic>
#include <ctime>
#include <filesystem>
#include <format>
#include <set>
#include <thread>

#include "base.hpp"

namespace fs = std::filesystem;

namespace pc {

namespace {

constexpr int WEEKS = 53;

void find_repos(const fs::path& dir, int depth, std::vector<std::string>& out) {
    static const std::set<std::string, std::less<>> skip{"node_modules", "snap", "target", "build", "venv"};
    std::error_code ec;
    if (fs::exists(dir / ".git", ec)) out.push_back(dir);
    if (depth == 0) return;
    for (fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
         it.increment(ec)) {
        std::error_code type;
        if (!it->is_directory(type) || it->is_symlink(type)) continue;
        const std::string name = it->path().filename();
        if (!name.starts_with('.') && !skip.contains(name)) find_repos(it->path(), depth - 1, out);
    }
}

std::string plural(std::size_t n, const char* word) { return std::format("{} {}{}", n, word, n == 1 ? "" : "s"); }

struct Commit {
    std::string id;
    std::int64_t when{};
};

Repo inspect(const std::string& path, const std::vector<std::string>& me, std::vector<Commit>& commits) {
    auto git = [&path](std::vector<std::string> args) {
        // No optional locks: never get in the way of a git command you are running.
        args.insert(args.begin(), {"git", "--no-optional-locks", "-C", path});
        return run(args);
    };
    Repo r{.path = path};
    const auto status = git({"status", "--porcelain"});
    if (status.code != 0) {
        r.problems = {"git could not read this project"};
        r.risk = 4;
        return r;
    }
    for (auto line : split(status.out, '\n')) r.changed.emplace_back(line);
    r.branch = git({"branch", "--show-current"}).out;
    r.branch.erase(r.branch.find_last_not_of('\n') + 1);
    if (git({"rev-parse", "--verify", "-q", "HEAD"}).code != 0) {
        if (!r.changed.empty()) {
            r.problems = {"never committed"};
            r.risk = 4;
        }
        return r;
    }
    r.last = static_cast<std::int64_t>(number(git({"log", "-1", "--format=%ct"}).out));
    if (words(git({"remote"}).out).empty()) {
        r.problems.push_back("no copy anywhere else");
        r.risk = 4;
    } else {
        for (auto line : split(git({"log", "--branches", "--not", "--remotes", "--format=%s"}).out, '\n'))
            r.unpushed.emplace_back(line);
        if (!r.unpushed.empty()) {
            r.problems.push_back(plural(r.unpushed.size(), "commit") + " not pushed");
            r.risk = 3;
        }
    }
    if (!r.changed.empty()) {
        r.problems.push_back(plural(r.changed.size(), "uncommitted change"));
        r.risk = std::max(r.risk, 2);
    }
    if (const auto n = split(git({"stash", "list"}).out, '\n').size()) {
        r.problems.push_back(plural(n, "stash") + (n > 1 ? " entries" : ""));
        r.risk = std::max(r.risk, 1);
    }
    std::vector<std::string> log{"log", "--branches", "--remotes", "--fixed-strings", "--since=371.days", "--format=%H %at"};
    log.insert(log.end(), me.begin(), me.end());
    r.weeks.assign(WEEKS, 0);
    const auto today = day_number(std::time(nullptr));
    for (auto line : split(git(log).out, '\n')) {
        const auto f = words(line);
        if (f.size() != 2) continue;
        const auto when = static_cast<std::int64_t>(number(f[1]));
        commits.push_back({std::string(f[0]), when});
        const auto week = (today - day_number(when)) / 7;
        if (week >= 0 && week < WEEKS) ++r.weeks[static_cast<std::size_t>(WEEKS - 1 - week)];
    }
    return r;
}

}  // namespace

std::int64_t day_number(std::int64_t t) {
    const std::time_t when = t;
    std::tm local{};
    localtime_r(&when, &local);
    local.tm_hour = local.tm_min = local.tm_sec = 0;
    return timegm(&local) / 86400;
}

RepoReport read_repos() {
    std::vector<std::string> paths, me;
    find_repos(home(), 4, paths);
    // Your commits only: cloned projects are full of other people's.
    for (const char* key : {"user.email", "user.name"}) {
        auto v = run({"git", "config", "--global", "--get", key}).out;
        v.erase(v.find_last_not_of('\n') + 1);
        if (!v.empty()) me.push_back("--author=" + v);
    }
    RepoReport report;
    report.repos.resize(paths.size());
    std::vector<std::vector<Commit>> commits(paths.size());
    std::atomic<std::size_t> next{};
    {
        std::vector<std::jthread> threads;
        for (int i = 0; i < 8; ++i)
            threads.emplace_back([&] {
                for (std::size_t k; (k = next++) < paths.size();)
                    report.repos[k] = inspect(paths[k], me, commits[k]);
            });
    }
    std::set<std::string> seen;  // the same commit can sit in two clones
    for (const auto& list : commits)
        for (const auto& c : list)
            if (seen.insert(c.id).second) ++report.days[day_number(c.when)], ++report.commits;
    const auto today = day_number(std::time(nullptr));
    int run_length = 0;
    std::int64_t previous = -10;
    for (const auto& [day, n] : report.days) {
        if (day > today - 7) report.this_week += n;
        if (day > today - 30) report.this_month += n;
        run_length = day == previous + 1 ? run_length + 1 : 1;
        report.longest_streak = std::max(report.longest_streak, run_length);
        previous = day;
    }
    if (previous >= today - 1) report.streak = run_length;  // today may still get its commit
    std::ranges::stable_sort(report.repos, [](const Repo& a, const Repo& b) {
        return a.risk != b.risk ? a.risk > b.risk : a.last > b.last;
    });
    report.at_risk = static_cast<int>(std::ranges::count_if(report.repos, [](const Repo& r) { return r.risk > 0; }));
    return report;
}

}  // namespace pc
