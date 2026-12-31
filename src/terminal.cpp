#include "terminal.hpp"

#include <poll.h>
#include <signal.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string_view>

namespace pc {

namespace {

termios original;
int wake_fd = -1;
volatile sig_atomic_t quit_requested = 0;
volatile sig_atomic_t active = 0;

constexpr std::string_view ENTER = "\033[?1049h\033[?25l\033[?1000h\033[?1003h\033[?1006h";
constexpr std::string_view LEAVE = "\033[0m\033[?1006l\033[?1003l\033[?1000l\033[?25h\033[?1049l";

void emit(std::string_view s) {
    [[maybe_unused]] auto n = write(STDOUT_FILENO, s.data(), s.size());
}

void restore() {
    if (!active) return;
    active = 0;
    emit(LEAVE);
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &original);
}

void on_signal(int sig) {
    const int saved = errno;
    if (sig != SIGWINCH) quit_requested = 1;
    std::uint64_t one = 1;
    [[maybe_unused]] auto n = write(wake_fd, &one, sizeof one);
    errno = saved;
}

void on_crash(int sig) {
    restore();
    signal(sig, SIG_DFL);
    raise(sig);
}

void handle(int sig, void (*f)(int)) {
    struct sigaction a{};
    a.sa_handler = f;
    sigemptyset(&a.sa_mask);
    sigaction(sig, &a, nullptr);
}

// Decodes complete keys from the front of buf, leaving an unfinished one behind.
std::vector<Event> decode(std::string& buf) {
    std::vector<Event> out;
    auto add = [&out](Key k, char ch = 0, int x = 0, int y = 0) { out.push_back({k, ch, x, y}); };
    std::size_t i = 0;
    while (i < buf.size()) {
        const char c = buf[i];
        if (c != '\033') {
            if (c == '\r' || c == '\n') add(Key::Enter);
            else if (c == '\t') add(Key::Tab);
            else if (c == 127 || c == 8) add(Key::Backspace);
            else add(Key::Char, c);
            ++i;
            continue;
        }
        if (i + 1 >= buf.size()) break;
        if (buf[i + 1] != '[' && buf[i + 1] != 'O') {
            add(Key::Esc);
            ++i;
            continue;
        }
        std::size_t end = i + 2;
        while (end < buf.size() && !(buf[end] >= '@' && buf[end] <= '~')) ++end;
        if (end >= buf.size()) break;
        const std::string body = buf.substr(i + 2, end - i - 2);
        switch (buf[end]) {
            case 'A': add(Key::Up); break;
            case 'B': add(Key::Down); break;
            case 'C': add(Key::Right); break;
            case 'D': add(Key::Left); break;
            case 'H': add(Key::Home); break;
            case 'F': add(Key::End); break;
            case 'Z': add(Key::BackTab); break;
            case '~':
                if (body == "5") add(Key::PageUp);
                else if (body == "6") add(Key::PageDown);
                else if (body == "1" || body == "7") add(Key::Home);
                else if (body == "4" || body == "8") add(Key::End);
                break;
            case 'M': {
                int button = 0, x = 0, y = 0;
                if (std::sscanf(body.c_str(), "<%d;%d;%d", &button, &x, &y) == 3) {
                    if (button == 0) add(Key::Click, 0, x - 1, y - 1);
                    else if (button >= 32 && button < 64) add(Key::Move, 0, x - 1, y - 1);
                    else if (button == 64) add(Key::WheelUp, 0, x - 1, y - 1);
                    else if (button == 65) add(Key::WheelDown, 0, x - 1, y - 1);
                }
                break;
            }
            default: break;
        }
        i = end + 1;
    }
    buf.erase(0, i);
    return out;
}

}  // namespace

std::pair<int, int> terminal_size() {
    winsize s{};
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &s) == 0 && s.ws_col && s.ws_row) return {s.ws_col, s.ws_row};
    return {100, 40};
}

Terminal::Terminal() {
    if (tcgetattr(STDIN_FILENO, &original) != 0) throw std::runtime_error("no keyboard to read from");
    wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (wake_fd < 0) throw std::runtime_error("could not set up events");
    for (int s : {SIGWINCH, SIGTERM, SIGHUP, SIGINT}) handle(s, on_signal);
    for (int s : {SIGSEGV, SIGABRT, SIGBUS, SIGFPE, SIGILL}) handle(s, on_crash);
    termios raw = original;
    cfmakeraw(&raw);
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw);
    active = 1;
    emit(ENTER);
}

Terminal::~Terminal() { restore(); }

bool Terminal::should_quit() const { return quit_requested; }

void Terminal::wake() {
    std::uint64_t one = 1;
    if (wake_fd >= 0) [[maybe_unused]] auto n = write(wake_fd, &one, sizeof one);
}

std::vector<Event> Terminal::wait(int timeout_ms) {
    pollfd p[2] = {{STDIN_FILENO, POLLIN, 0}, {wake_fd, POLLIN, 0}};
    // A lone Esc byte may be the start of an arrow key: give the rest a moment.
    const bool partial = !pending_.empty();
    int n = poll(p, 2, partial ? 30 : timeout_ms);
    if (n < 0) return {};
    if (p[1].revents) {
        std::uint64_t count;
        [[maybe_unused]] auto r = read(wake_fd, &count, sizeof count);
    }
    if (p[0].revents) {
        char buf[512];
        ssize_t got = read(STDIN_FILENO, buf, sizeof buf);
        if (got <= 0) {  // the terminal window is gone
            quit_requested = 1;
            return {};
        }
        pending_.append(buf, static_cast<std::size_t>(got));
        return decode(pending_);
    }
    if (partial && !p[1].revents) {
        const bool esc = pending_ == "\033";
        pending_.clear();
        if (esc) return {{Key::Esc}};
    }
    return {};
}

}  // namespace pc
