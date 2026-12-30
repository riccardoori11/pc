// Small helpers shared by everything: colours, text formatting, running commands.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace pc {

struct Rgb {
    std::uint8_t r{}, g{}, b{};
    friend constexpr bool operator==(const Rgb&, const Rgb&) = default;
};

constexpr Rgb mix(Rgb a, Rgb b, double t) {
    auto lerp = [t](int x, int y) { return static_cast<std::uint8_t>(x + (y - x) * t); };
    return {lerp(a.r, b.r), lerp(a.g, b.g), lerp(a.b, b.b)};
}

namespace color {
inline constexpr Rgb black{0, 0, 0};
inline constexpr Rgb text{200, 209, 248};
inline constexpr Rgb dim{110, 120, 168};
inline constexpr Rgb line{59, 68, 107};
inline constexpr Rgb track{32, 36, 56};
inline constexpr Rgb select{42, 56, 100};
inline constexpr Rgb blue{122, 162, 247};
inline constexpr Rgb cyan{94, 205, 255};
inline constexpr Rgb teal{90, 220, 200};
inline constexpr Rgb green{158, 216, 106};
inline constexpr Rgb yellow{235, 190, 100};
inline constexpr Rgb orange{255, 158, 100};
inline constexpr Rgb red{247, 108, 132};
inline constexpr Rgb pink{255, 130, 200};
inline constexpr Rgb purple{187, 154, 247};
}  // namespace color

// Green when low, through yellow, to red when high.
constexpr Rgb heat(double t) {
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    return t < 0.6 ? mix(color::green, color::yellow, t / 0.6)
                   : mix(color::yellow, color::red, (t - 0.6) / 0.4);
}

std::string human(double bytes);
std::string human_age(double seconds);
std::string ago(std::int64_t unix_time);

std::vector<std::string_view> split(std::string_view s, char by);
std::vector<std::string_view> words(std::string_view s);
double number(std::string_view s);
bool contains_nocase(std::string_view text, std::string_view part);

// Empty when the file cannot be read.
std::string slurp(const std::string& path);
// slurp without surrounding whitespace, for one-value files in /sys.
std::string slurp_line(const std::string& path);

const std::string& home();
std::string tilde(const std::string& path);

struct RunResult {
    int code{-1};  // -1: could not start, or took too long
    std::string out;
};
// The output includes error messages only if asked for.
RunResult run(const std::vector<std::string>& argv, int timeout_ms = 15000, bool with_errors = false);
// Opens a file or folder in the desktop's own app, without waiting for it.
void open_in_desktop(const std::string& path);

}  // namespace pc
