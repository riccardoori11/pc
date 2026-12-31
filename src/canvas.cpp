#include "canvas.hpp"

#include <unistd.h>
#include <wchar.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <format>

namespace pc {

namespace {

// Reads one UTF-8 character. Broken bytes and control characters become '?', so
// a strange file name can never send commands to the terminal.
char32_t next_char(std::string_view& s) {
    auto b = static_cast<unsigned char>(s[0]);
    int len = b < 0x80 ? 1 : (b >> 5) == 6 ? 2 : (b >> 4) == 14 ? 3 : (b >> 3) == 30 ? 4 : 0;
    char32_t ch = len == 1 ? b : len ? static_cast<char32_t>(b & (0x7F >> len)) : U'?';
    if (len == 0 || static_cast<std::size_t>(len) > s.size()) {
        s.remove_prefix(1);
        return U'?';
    }
    for (int i = 1; i < len; ++i) {
        auto c = static_cast<unsigned char>(s[static_cast<std::size_t>(i)]);
        if ((c >> 6) != 2) {
            s.remove_prefix(1);
            return U'?';
        }
        ch = (ch << 6) | (c & 0x3F);
    }
    s.remove_prefix(static_cast<std::size_t>(len));
    bool control = ch < 0x20 || (ch >= 0x7F && ch < 0xA0) || (ch >= 0x200B && ch <= 0x200F) ||
                   (ch >= 0x2028 && ch <= 0x202E) || (ch >= 0x2066 && ch <= 0x2069) || ch > 0x10FFFF ||
                   (ch >= 0xD800 && ch < 0xE000);
    return control ? U'?' : ch;
}

int char_width(char32_t ch) {
    if (ch < 0x300 || (ch >= 0x2500 && ch < 0x2600)) return 1;
    int w = wcwidth(static_cast<wchar_t>(ch));
    return w < 0 ? 1 : w;
}

void append_utf8(std::string& out, char32_t c) {
    auto add = [&out](unsigned v) { out += static_cast<char>(v); };
    if (c < 0x80) add(c);
    else if (c < 0x800) add(0xC0 | c >> 6), add(0x80 | (c & 63));
    else if (c < 0x10000) add(0xE0 | c >> 12), add(0x80 | (c >> 6 & 63)), add(0x80 | (c & 63));
    else add(0xF0 | c >> 18), add(0x80 | (c >> 12 & 63)), add(0x80 | (c >> 6 & 63)), add(0x80 | (c & 63));
}

bool true_color() {
    static const bool yes = [] {
        // tmux accepts every colour but rounds them unless the terminal outside allows more.
        if (std::getenv("TMUX") &&
            !run({"tmux", "display-message", "-p", "#{client_termfeatures}"}, 1000).out.contains("RGB")) return false;
        const char* e = std::getenv("COLORTERM");
        return e && (std::string_view(e) == "truecolor" || std::string_view(e) == "24bit");
    }();
    return yes;
}

// From a darker shade to the full colour. With only 256 colours the steps
// between would land on other hues, so use the plain colour there.
Rgb shade(Rgb c, double from, double t) {
    return true_color() ? mix(mix(c, color::black, 1 - from), c, t) : c;
}

// Nearest entry in the fixed part of the 256-colour table.
int to_256(Rgb c) {
    auto level = [](int v) { return v < 48 ? 0 : v < 115 ? 1 : (v - 35) / 40; };
    auto value = [](int l) { return l ? 55 + 40 * l : 0; };
    auto distance = [c](int r, int g, int b) {
        return (r - c.r) * (r - c.r) + (g - c.g) * (g - c.g) + (b - c.b) * (b - c.b);
    };
    int r = level(c.r), g = level(c.g), b = level(c.b);
    int gray = std::clamp(((c.r + c.g + c.b) / 3 - 3) / 10, 0, 23), gv = 8 + 10 * gray;
    return distance(gv, gv, gv) < distance(value(r), value(g), value(b)) ? 232 + gray
                                                                       : 16 + 36 * r + 6 * g + b;
}

struct Pen {
    std::string& out;
    std::optional<Cell> last{};

    void draw(const Cell& c) {
        if (c.ch == 0) return;
        if (!last || last->bold != c.bold || (last->bg && !c.bg)) {
            out += c.bold ? "\033[0;1m" : "\033[0m";
            last.reset();
        }
        if (!last || last->fg != c.fg) paint(38, c.fg);
        if (c.bg && (!last || last->bg != c.bg)) paint(48, *c.bg);
        append_utf8(out, c.ch);
        last = c;
    }
    void paint(int kind, Rgb c) {
        if (true_color()) std::format_to(std::back_inserter(out), "\033[{};2;{};{};{}m", kind, c.r, c.g, c.b);
        else std::format_to(std::back_inserter(out), "\033[{};5;{}m", kind, to_256(c));
    }
};

constexpr char32_t LOWER = U'\u2580';  // + 1..8 eighths filled from the bottom
constexpr char32_t LEFT = U'\u2590';   // - 1..8 eighths filled from the left

}  // namespace

int text_width(std::string_view s) {
    int w = 0;
    while (!s.empty()) w += char_width(next_char(s));
    return w;
}

void Canvas::put(int x, int y, char32_t ch, const Style& s) {
    if (x < 0 || y < 0 || x >= w_ || y >= h_) return;
    Cell& c = cells_[static_cast<std::size_t>(y * w_ + x)];
    c.ch = ch;
    c.fg = s.fg;
    c.bold = s.bold;
    if (s.bg) c.bg = s.bg;
}

void Canvas::fill(const Rect& r, Rgb bg) {
    for (int y = r.y; y < r.y + r.h; ++y)
        for (int x = r.x; x < r.x + r.w; ++x) put(x, y, U' ', {.bg = bg});
}

int Canvas::text(int x, int y, std::string_view s, const Style& style, int max) {
    max = std::min(max, w_ - x);
    if (max <= 0) return 0;
    const bool cut = text_width(s) > max;
    const int room = cut ? max - 1 : max;
    int used = 0;
    while (!s.empty()) {
        char32_t ch = next_char(s);
        int w = char_width(ch);
        if (w == 0) continue;
        if (used + w > room) break;
        put(x + used, y, ch, style);
        if (w == 2) put(x + used + 1, y, 0, style);
        used += w;
    }
    if (cut) put(x + used++, y, U'…', style);
    return used;
}

void Canvas::text_right(int right, int y, std::string_view s, const Style& style) {
    text(right - text_width(s), y, s, style);
}

void Canvas::box(const Rect& r, std::string_view title, std::string_view right, Rgb accent) {
    if (r.w < 2 || r.h < 2) return;
    const Style line{.fg = color::line};
    for (int x = r.x + 1; x < r.x + r.w - 1; ++x) put(x, r.y, U'─', line), put(x, r.y + r.h - 1, U'─', line);
    for (int y = r.y + 1; y < r.y + r.h - 1; ++y) put(r.x, y, U'│', line), put(r.x + r.w - 1, y, U'│', line);
    put(r.x, r.y, U'╭', line), put(r.x + r.w - 1, r.y, U'╮', line);
    put(r.x, r.y + r.h - 1, U'╰', line), put(r.x + r.w - 1, r.y + r.h - 1, U'╯', line);
    int used = 0;
    if (!title.empty() && r.w > 8) {
        put(r.x + 2, r.y, U' ', {});
        used = text(r.x + 3, r.y, title, {.fg = accent, .bold = true}, r.w - 6);
        put(r.x + 3 + used, r.y, U' ', {});
    }
    if (int w = text_width(right); w && r.w > used + w + 9) {
        put(r.x + r.w - w - 4, r.y, U' ', {});
        text(r.x + r.w - w - 3, r.y, right, {.fg = color::dim});
        put(r.x + r.w - 3, r.y, U' ', {});
    }
}

void Canvas::bar(int x, int y, int w, double fraction, Rgb c, std::optional<Rgb> track) {
    int eighths = static_cast<int>(std::lround(std::clamp(fraction, 0.0, 1.0) * w * 8));
    if (fraction > 0) eighths = std::max(eighths, 1);
    for (int i = 0; i < w; ++i) {
        int here = std::clamp(eighths - i * 8, 0, 8);
        put(x + i, y, here ? LEFT - static_cast<char32_t>(here) : U' ', {.fg = shade(c, 0.65, w > 1 ? static_cast<double>(i) / (w - 1) : 1), .bg = track});
    }
}

void Canvas::stacked(int x, int y, int w, std::span<const std::pair<double, Rgb>> parts) {
    double sum = 0;
    int from = 0;
    fill({x, y, w, 1}, color::track);
    for (auto [part, c] : parts) {
        sum += part;
        int to = std::clamp(static_cast<int>(std::lround(sum * w)), from, w);
        for (int i = from; i < to; ++i) put(x + i, y, U'█', {.fg = c});
        from = to;
    }
}

void Canvas::area(const Rect& r, std::span<const double> values, Rgb low, Rgb high) {
    for (int i = 0; i < r.w; ++i) {
        auto back = static_cast<std::size_t>(r.w - i);
        if (back > values.size() || values[values.size() - back] < 0) {
            put(r.x + i, r.y + r.h - 1, LOWER + 1, {.fg = color::track});
            continue;
        }
        double v = std::clamp(values[values.size() - back], 0.0, 1.0);
        int eighths = std::max(1, static_cast<int>(std::lround(v * r.h * 8)));
        for (int row = 0; row < r.h; ++row) {
            int here = std::clamp(eighths - row * 8, 0, 8);
            if (!here) break;
            Rgb c = mix(low, high, r.h > 1 ? static_cast<double>(row) / (r.h - 1) : v);
            put(r.x + i, r.y + r.h - 1 - row, LOWER + static_cast<char32_t>(here), {.fg = c});
        }
    }
}

void Canvas::columns(const Rect& r, std::span<const int> values, Rgb c) {
    if (values.empty() || r.h < 1) return;
    const int n = static_cast<int>(values.size());
    const int step = std::max(1, r.w / n), wide = std::max(1, step - 1);
    const int top = std::max(1, *std::ranges::max_element(values));
    for (int i = 0; i < n; ++i) {
        int v = values[static_cast<std::size_t>(i)];
        int eighths = v ? std::max(1, v * r.h * 8 / top) : 0;
        for (int k = 0; k < wide && i * step + k < r.w; ++k) {
            const int x = r.x + i * step + k;
            if (!v) put(x, r.y + r.h - 1, LOWER + 1, {.fg = color::track});
            for (int row = 0; row * 8 < eighths; ++row)
                put(x, r.y + r.h - 1 - row, LOWER + static_cast<char32_t>(std::min(8, eighths - row * 8)),
                    {.fg = shade(c, 0.6, (row + 1.0) / r.h)});
        }
    }
}

void Canvas::sparkline(int x, int y, int w, std::span<const double> values, double top, Rgb c) {
    if (values.size() > static_cast<std::size_t>(w)) values = values.last(static_cast<std::size_t>(w));
    x += w - static_cast<int>(values.size());
    for (double v : values) {
        double part = std::clamp(v / std::max(top, 1e-9), 0.0, 1.0);
        put(x++, y, LOWER + 1 + static_cast<char32_t>(std::lround(part * 7)),
            {.fg = mix(color::line, c, 0.25 + 0.75 * part)});
    }
}

// Squarified treemap (Bruls, Huizing, van Wijk). Heights count double because a
// terminal cell is about twice as tall as it is wide.
void treemap(Canvas& c, const Rect& r, std::vector<Tile>& tiles) {
    double total = 0;
    for (const auto& t : tiles) total += std::max(0.0, t.value);
    if (total <= 0 || r.w < 2 || r.h < 1) return;
    double x = 0, y = 0, w = r.w, h = r.h * 2.0;
    const double scale = w * h / total;
    for (std::size_t i = 0; i < tiles.size();) {
        const double side = std::min(w, h);
        if (side <= 0.01) break;
        double sum = 0, worst = 1e18;
        std::size_t end = i;
        for (; end < tiles.size(); ++end) {
            double big = std::max(tiles[i].value * scale, 1e-9), small = std::max(tiles[end].value * scale, 1e-9);
            double s = sum + small;
            double ratio = std::max(side * side * big / (s * s), s * s / (side * side * small));
            if (ratio > worst) break;
            worst = ratio;
            sum = s;
        }
        const double thick = sum / side;
        double along = 0;
        for (std::size_t k = i; k < end; ++k) {
            double len = std::max(tiles[k].value * scale, 1e-9) / thick;
            double tx = x, ty = y, tw = thick, th = len;
            if (w >= h) ty += along;
            else tx += along, tw = len, th = thick;
            along += len;
            int x0 = static_cast<int>(std::lround(tx)), x1 = static_cast<int>(std::lround(tx + tw));
            int y0 = static_cast<int>(std::lround(ty / 2)), y1 = static_cast<int>(std::lround((ty + th) / 2));
            x1 = std::min(x1, r.w), y1 = std::min(y1, r.h);
            tiles[k].at = {r.x + x0, r.y + y0, x1 - x0, y1 - y0};
        }
        if (w >= h) x += thick, w -= thick;
        else y += thick, h -= thick;
        i = end;
    }
    for (const auto& t : tiles) {
        const Rect& b = t.at;
        if (b.w < 1 || b.h < 1) continue;
        const Rgb fill = mix(color::black, t.color, t.selected ? 0.75 : 0.36);
        const Rgb ink = t.selected ? color::black : mix(t.color, Rgb{255, 255, 255}, 0.35);
        const int wide = std::max(1, b.w - 1);  // leaves a gap on the right
        for (int row = 0; row < b.h; ++row)
            for (int col = 0; col < wide; ++col) {
                // Half a cell at the bottom matches the one-column gap at the side.
                if (row == b.h - 1 && b.h > 1) c.put(b.x + col, b.y + row, U'▀', {.fg = fill});
                else c.put(b.x + col, b.y + row, U' ', {.bg = fill});
            }
        if (wide >= 5) {
            c.text(b.x + 1, b.y, t.label, {.fg = ink, .bold = true}, wide - 2);
            if (b.h >= 3) c.text(b.x + 1, b.y + 1, t.detail, {.fg = mix(ink, fill, 0.25)}, wide - 2);
        }
    }
}

std::string to_text(const Canvas& c, bool with_color) {
    int last = c.height() - 1;
    auto blank = [](const Cell& x) { return x.ch == U' ' && !x.bg; };
    while (last >= 0 && std::ranges::all_of(c.row(last), blank)) --last;
    std::string out;
    for (int y = 0; y <= last; ++y) {
        auto row = c.row(y);
        while (!row.empty() && blank(row.back())) row = row.first(row.size() - 1);
        Pen pen{out};
        for (const Cell& cell : row) {
            if (with_color) pen.draw(cell);
            else if (cell.ch) append_utf8(out, cell.ch);
        }
        if (with_color && !row.empty()) out += "\033[0m";
        out += '\n';
    }
    return out;
}

void Screen::present(const Canvas& c) {
    std::string out = "\033[?2026h";  // hold the display until the frame is complete
    const bool all = width_ != c.width() || height_ != c.height();
    if (all) {
        width_ = c.width(), height_ = c.height();
        last_.assign(static_cast<std::size_t>(width_ * height_), {});
        out += "\033[0m\033[2J";
    }
    for (int y = 0; y < height_; ++y) {
        auto row = c.row(y);
        auto old = std::span(last_).subspan(static_cast<std::size_t>(y * width_), static_cast<std::size_t>(width_));
        if (!all && std::ranges::equal(row, old)) continue;
        auto n = static_cast<int>(row.size());
        int from = 0, to = n;
        if (!all) {
            while (row[static_cast<std::size_t>(from)] == old[static_cast<std::size_t>(from)]) ++from;
            while (row[static_cast<std::size_t>(to - 1)] == old[static_cast<std::size_t>(to - 1)]) --to;
            while (from > 0 && row[static_cast<std::size_t>(from)].ch == 0) --from;
        }
        std::format_to(std::back_inserter(out), "\033[{};{}H", y + 1, from + 1);
        Pen pen{out};
        for (int x = from; x < to; ++x) pen.draw(row[static_cast<std::size_t>(x)]);
        std::ranges::copy(row, old.begin());
    }
    out += "\033[0m\033[?2026l";
    for (std::string_view rest = out; !rest.empty();) {
        ssize_t n = write(STDOUT_FILENO, rest.data(), rest.size());
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        rest.remove_prefix(static_cast<std::size_t>(n));
    }
}

}  // namespace pc
