#include "tmux.hpp"

#include <algorithm>
#include <format>

namespace pc {

namespace {

// Plain text in the bar's own colours, or white on red when something is wrong.
std::string part(const char* label, double value, bool wrong, const char* after = "") {
    // Padded, so that the bar keeps still when a number gets longer.
    return std::format("│{} {} {:<4}{} {}", wrong ? "#[bg=#b3123a,fg=#ffffff,bold]" : "", label,
                       std::format("{:.0f}%", std::clamp(value, 0.0, 1.0) * 100), after, wrong ? "#[default]" : "");
}

}  // namespace

std::string tmux_line(const Snapshot& s, double load) {
    const double memory = s.mem_total ? static_cast<double>(s.mem_used()) / static_cast<double>(s.mem_total) : 0;
    auto line = part("mem", memory, memory >= 0.9);
    // A busy moment is normal. It is wrong when programs have been queueing for a minute.
    line += part("cpu", s.cpu, s.cpu >= 0.9 && load > static_cast<double>(s.cores.size()));
    if (const auto& b = s.battery; b.present)
        line += part("bat", b.level, !b.charging && !b.full && b.level <= 0.15, b.charging ? "↑" : "");
    return line;
}

}  // namespace pc
