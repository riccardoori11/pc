#include "base.hpp"

#include <fcntl.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <format>

extern char** environ;

namespace pc {

std::string human(double n) {
    for (const char* unit : {"B", "KB", "MB"}) {
        if (n < 1024) return std::format("{:.0f} {}", n, unit);
        n /= 1024;
    }
    return n < 1024 ? std::format("{:.1f} GB", n) : std::format("{:.1f} TB", n / 1024);
}

std::string human_age(double seconds) {
    auto s = static_cast<long>(seconds);
    if (s < 60) return std::format("{}s", s);
    if (s < 3600) return std::format("{}m", s / 60);
    if (s < 86400) return std::format("{}h {:02}m", s / 3600, s % 3600 / 60);
    return std::format("{}d {}h", s / 86400, s % 86400 / 3600);
}

std::string ago(std::int64_t t) {
    if (t <= 0) return "age unknown";
    auto days = (std::time(nullptr) - t) / 86400;
    if (days < 1) return "today";
    if (days < 60) return std::format("{}d ago", days);
    return std::format("{}mo ago", days / 30);
}

std::vector<std::string_view> split(std::string_view s, char by) {
    std::vector<std::string_view> out;
    while (!s.empty()) {
        auto end = std::min(s.find(by), s.size());
        out.push_back(s.substr(0, end));
        s.remove_prefix(std::min(end + 1, s.size()));
    }
    return out;
}

std::vector<std::string_view> words(std::string_view s) {
    std::vector<std::string_view> out;
    for (std::size_t i = 0; i < s.size();) {
        i = s.find_first_not_of(" \t\n", i);
        if (i == s.npos) break;
        auto end = std::min(s.find_first_of(" \t\n", i), s.size());
        out.push_back(s.substr(i, end - i));
        i = end;
    }
    return out;
}

double number(std::string_view s) {
    double v = 0;
    std::from_chars(s.data(), s.data() + s.size(), v);
    return v;
}

bool contains_nocase(std::string_view text, std::string_view part) {
    auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; };
    return !std::ranges::search(text, part, {}, lower, lower).empty() || part.empty();
}

std::string slurp(const std::string& path) {
    std::string out;
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return out;
    char buf[8192];
    for (ssize_t n; (n = read(fd, buf, sizeof buf)) > 0;) out.append(buf, static_cast<std::size_t>(n));
    close(fd);
    return out;
}

std::string slurp_line(const std::string& path) {
    auto s = slurp(path);
    s.erase(s.find_last_not_of(" \t\r\n") + 1);
    return s;
}

const std::string& home() {
    static const std::string dir = [] {
        if (const char* h = std::getenv("HOME"); h && *h == '/') return std::string(h);
        const passwd* p = getpwuid(getuid());
        return std::string(p ? p->pw_dir : "/");
    }();
    return dir;
}

std::string tilde(const std::string& path) {
    if (path == home()) return "~";
    return path.starts_with(home() + "/") ? "~" + path.substr(home().size()) : path;
}

namespace {

// Starts argv with no input. Output goes to out_fd, or nowhere if -1; errors only if asked for.
pid_t spawn(const std::vector<std::string>& argv, int out_fd, bool with_errors = false) {
    std::vector<char*> args;
    for (const auto& a : argv) args.push_back(const_cast<char*>(a.c_str()));
    args.push_back(nullptr);
    posix_spawn_file_actions_t io;
    posix_spawn_file_actions_init(&io);
    posix_spawn_file_actions_addopen(&io, 0, "/dev/null", O_RDONLY, 0);
    if (out_fd >= 0) posix_spawn_file_actions_adddup2(&io, out_fd, 1);
    else posix_spawn_file_actions_addopen(&io, 1, "/dev/null", O_WRONLY, 0);
    if (with_errors) posix_spawn_file_actions_adddup2(&io, 1, 2);
    else posix_spawn_file_actions_addopen(&io, 2, "/dev/null", O_WRONLY, 0);
    pid_t pid = -1;
    int err = posix_spawnp(&pid, args[0], &io, nullptr, args.data(), environ);
    posix_spawn_file_actions_destroy(&io);
    return err ? -1 : pid;
}

}  // namespace

RunResult run(const std::vector<std::string>& argv, int timeout_ms, bool with_errors) {
    using clock = std::chrono::steady_clock;
    RunResult r;
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) != 0) return r;
    pid_t pid = spawn(argv, fds[1], with_errors);
    close(fds[1]);
    if (pid < 0) {
        close(fds[0]);
        return r;
    }
    const auto deadline = clock::now() + std::chrono::milliseconds(timeout_ms);
    bool finished = false;
    char buf[16384];
    while (true) {
        auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - clock::now()).count();
        pollfd p{fds[0], POLLIN, 0};
        int ready = left > 0 ? poll(&p, 1, static_cast<int>(left)) : 0;
        if (ready < 0 && errno == EINTR) continue;
        if (ready <= 0) break;
        ssize_t n = read(fds[0], buf, sizeof buf);
        if (n <= 0) {
            finished = n == 0;
            break;
        }
        r.out.append(buf, static_cast<std::size_t>(n));
    }
    close(fds[0]);
    if (!finished) kill(pid, SIGKILL);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (finished && WIFEXITED(status)) r.code = WEXITSTATUS(status);
    return r;
}

void open_in_desktop(const std::string& path) {
    // setsid -f detaches it, so it survives pc closing.
    pid_t pid = spawn({"setsid", "-f", "xdg-open", path}, -1);
    if (pid > 0) waitpid(pid, nullptr, 0);
}

}  // namespace pc
