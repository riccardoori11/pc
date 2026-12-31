#include "tmux.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>

#include "base.hpp"

namespace pc {

namespace {

constexpr Rgb BACK{26, 27, 38};

std::string hex(Rgb c) { return std::format("#{:02x}{:02x}{:02x}", c.r, c.g, c.b); }

// A label, a small gauge and the number, all on red when something is wrong.
std::string part(const char* label, double value, Rgb hue, bool wrong, const char* after = "") {
    static constexpr std::array gauge{"▁", "▂", "▃", "▄", "▅", "▆", "▇", "█"};
    value = std::clamp(value, 0.0, 1.0);
    const auto* level = gauge[static_cast<std::size_t>(std::lround(value * 7))];
    const auto back = hex(wrong ? color::red : BACK), dim = hex(wrong ? BACK : color::dim), bright = hex(wrong ? BACK : hue);
    return std::format("#[bg={},fg={}{}] {} #[fg={}]{} {:.0f}%{} ", back, dim, wrong ? ",bold" : ",nobold", label, bright, level, value * 100, after);
}

}  // namespace

std::string tmux_line(const Snapshot& s, double load) {
    const double memory = s.mem_total ? static_cast<double>(s.mem_used()) / static_cast<double>(s.mem_total) : 0;
    auto line = part("mem", memory, heat(memory), memory >= 0.9);
    // A busy moment is normal. It is wrong when programs have been queueing for a minute.
    line += part("cpu", s.cpu, heat(s.cpu), s.cpu >= 0.9 && load > static_cast<double>(s.cores.size()));
    if (const auto& b = s.battery; b.present) {
        const bool plugged = b.charging || b.full;
        line += part("bat", b.level, plugged ? color::green : heat(1 - b.level), !plugged && b.level <= 0.15, plugged ? "+" : "");
    }
    return line + "#[default]";
}

}  // namespace pc
