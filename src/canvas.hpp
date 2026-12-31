// A grid of coloured characters, plus the shapes every screen is drawn from.
#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "base.hpp"

namespace pc {

struct Rect {
    int x{}, y{}, w{}, h{};
    Rect inner() const { return {x + 2, y + 1, w - 4, h - 2}; }
    bool has(int px, int py) const { return px >= x && px < x + w && py >= y && py < y + h; }
};

struct Style {
    Rgb fg = color::text;
    std::optional<Rgb> bg{};  // unset: keep whatever is already behind the text
    bool bold = false;
};

struct Cell {
    char32_t ch = U' ';  // 0: right half of a wide character
    Rgb fg = color::text;
    std::optional<Rgb> bg{};
    bool bold = false;
    friend bool operator==(const Cell&, const Cell&) = default;
};

class Canvas {
public:
    Canvas(int width, int height) : w_{width}, h_{height}, cells_(static_cast<std::size_t>(width * height)) {}
    int width() const { return w_; }
    int height() const { return h_; }
    std::span<const Cell> row(int y) const {
        return std::span(cells_).subspan(static_cast<std::size_t>(y * w_), static_cast<std::size_t>(w_));
    }

    void put(int x, int y, char32_t ch, const Style& s);
    void fill(const Rect& r, Rgb bg);
    // Draws text cut to max columns (with an ellipsis); returns the columns used.
    int text(int x, int y, std::string_view s, const Style& style = {}, int max = 1 << 20);
    // Same, but ending at column right (exclusive).
    void text_right(int right, int y, std::string_view s, const Style& style = {});

    void box(const Rect& r, std::string_view title, std::string_view right = {}, Rgb accent = color::blue);
    // Pass no track inside lists, where a filled background on every row is too heavy.
    void bar(int x, int y, int w, double fraction, Rgb c, std::optional<Rgb> track = color::track);
    // Parts of a whole, side by side. Each part is a fraction of the full width.
    void stacked(int x, int y, int w, std::span<const std::pair<double, Rgb>> parts);
    // Filled history chart, newest value on the right. Values are 0..1; below 0 leaves a gap.
    void area(const Rect& r, std::span<const double> values, Rgb low, Rgb high);
    // One column group per value, scaled to the largest.
    void columns(const Rect& r, std::span<const int> values, Rgb c);
    void sparkline(int x, int y, int w, std::span<const double> values, double top, Rgb c);

private:
    int w_, h_;
    std::vector<Cell> cells_;
};

int text_width(std::string_view s);

struct Tile {
    std::string label, detail;
    double value{};
    Rgb color{};
    bool selected = false;
    Rect at{};  // set by treemap()
};
// Draws tiles with areas in proportion to their values. Expects them largest first.
void treemap(Canvas& c, const Rect& r, std::vector<Tile>& tiles);

// Terminal escape codes for a canvas, for printing it once.
std::string to_text(const Canvas& c, bool with_color);

// Sends only what changed since the last frame.
class Screen {
public:
    void present(const Canvas& c);
    void reset() { width_ = 0; }

private:
    int width_{}, height_{};
    std::vector<Cell> last_;
};

}  // namespace pc
