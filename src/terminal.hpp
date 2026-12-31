// Full-screen terminal mode, keyboard and mouse.
#pragma once

#include <string>
#include <utility>
#include <vector>

namespace pc {

enum class Key {
    Char, Up, Down, Left, Right, Enter, Esc, Tab, BackTab, Backspace,
    PageUp, PageDown, Home, End, Click, Move, WheelUp, WheelDown
};

struct Event {
    Key key{};
    char ch{};       // for Key::Char
    int x{}, y{};    // for the mouse
};

std::pair<int, int> terminal_size();  // columns, rows

// Takes over the terminal while it exists and always puts it back, including
// when the program crashes or is told to stop.
class Terminal {
public:
    Terminal();
    ~Terminal();
    Terminal(const Terminal&) = delete;
    Terminal& operator=(const Terminal&) = delete;

    // Waits for input, wake() or the timeout.
    std::vector<Event> wait(int timeout_ms);
    bool should_quit() const;

    // Makes wait() return early. Safe from any thread.
    static void wake();

private:
    std::string pending_;
};

}  // namespace pc
