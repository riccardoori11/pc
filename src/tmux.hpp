// One line for tmux's status bar.
#pragma once

#include <string>

#include "system.hpp"

namespace pc {

// Memory, processor and battery with tmux's own colour codes. `load` is how many
// programs wanted a processor core over the last minute.
std::string tmux_line(const Snapshot& s, double load);

}  // namespace pc
