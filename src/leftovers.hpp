// Finding apps that are installed twice, and data that removed apps left behind.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace pc {

struct Copy {
    std::string source;  // Flatpak, Snap or System
    std::string remove;  // the command that uninstalls it, or where it is if it has none
    std::uint64_t bytes{};
    std::int64_t used{};  // when its data last changed, 0 when not known
    bool open{}, never_opened{};
};
struct Twin {
    std::string name;
    std::vector<Copy> copies;
};
struct Leftover {
    std::string name, source;
    std::vector<std::string> folders;  // full paths
    std::uint64_t bytes{};
    std::int64_t used{};
};
struct LeftoverReport {
    std::vector<Twin> twice;
    std::vector<Leftover> left;  // largest first
    std::string problem;         // what could not be checked
    std::uint64_t total() const;
};
LeftoverReport find_leftovers();

// Moves its folders to the trash. Returns why not, or nothing when it worked.
std::string move_to_trash(const Leftover& l);

}  // namespace pc
