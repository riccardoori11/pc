#include "leftovers.hpp"

#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <set>
#include <sstream>

#include "base.hpp"
#include "disk.hpp"

namespace pc {

namespace {

namespace fs = std::filesystem;

constexpr std::uint64_t WORTH_SHOWING = 1 << 20;  // KDE makes tiny folders for browsers you never had

// Apps from the system's own packages keep data under names of their own choosing.
// Add an entry here to teach pc a new one.
struct Known {
    std::string name;
    std::vector<std::string> folders;   // inside the home folder
    std::vector<std::string> commands;  // any of these means it is still installed
};
const std::vector<Known>& known_apps() {
    static const std::vector<Known> all{
        {"google-chrome", {".config/google-chrome", ".cache/google-chrome"}, {"google-chrome", "google-chrome-stable"}},
        {"chromium", {".config/chromium", ".cache/chromium"}, {"chromium", "chromium-browser"}},
        {"brave", {".config/BraveSoftware", ".cache/BraveSoftware"},
         {"brave", "brave-browser", "brave-browser-stable", "brave-browser-beta", "brave-browser-nightly"}},
        {"edge", {".config/microsoft-edge", ".cache/microsoft-edge"}, {"microsoft-edge", "microsoft-edge-stable"}},
        {"vivaldi", {".config/vivaldi", ".cache/vivaldi"}, {"vivaldi", "vivaldi-stable"}},
        {"firefox", {".mozilla/firefox", ".config/mozilla/firefox", ".cache/mozilla/firefox"}, {"firefox", "firefox-esr"}},
        {"discord", {".config/discord"}, {"discord", "Discord"}},
        {"slack", {".config/Slack"}, {"slack"}},
        {"spotify", {".config/spotify", ".cache/spotify"}, {"spotify"}},
        {"vscode", {".config/Code", ".vscode"}, {"code"}},
        {"wine", {".wine"}, {"wine"}},
    };
    return all;
}

// The full path of a command, empty if there is no such program.
std::string find_command(const std::string& command) {
    if (command.starts_with('/')) return access(command.c_str(), X_OK) == 0 ? command : "";
    const char* path = std::getenv("PATH");
    // tmux and desktop launchers can have a shorter PATH than the shell, so look in the usual places too.
    const auto places = std::string(path ? path : "") + ":/usr/bin:/usr/local/bin:" + home() + "/.local/bin";
    for (auto dir : split(places, ':'))
        if (auto full = std::string(dir) + "/" + command; !dir.empty() && access(full.c_str(), X_OK) == 0) return full;
    return {};
}
bool can_run(const std::string& command) { return !find_command(command).empty(); }

// An entry in the application menu.
struct Launcher {
    std::string name{}, source{}, id{}, path{}, command{};
};

std::string first_word(std::string_view command) {
    if (command.starts_with('"')) return std::string(command.substr(1, command.find('"', 1) - 1));
    const auto w = words(command);
    return w.empty() ? "" : std::string(w[0]);
}

// Empty name: not something that counts as an installed app.
Launcher read_launcher(const fs::path& file) {
    Launcher l{.source = "System", .id = file.stem(), .path = file};
    std::string name;
    bool inside = false;
    std::istringstream text(slurp(file));
    for (std::string line; std::getline(text, line);) {
        if (line.starts_with('[')) {
            inside = line == "[Desktop Entry]";
            continue;
        }
        const auto equals = line.find('=');
        if (!inside || equals == line.npos) continue;
        const auto key = line.substr(0, equals), value = line.substr(equals + 1);
        if (key == "Name") name = value;
        else if ((key == "NoDisplay" || key == "Hidden") && value == "true") return l;
        // Web pages and games started through another app are not copies of it.
        else if (key == "Exec" && (value.contains("--app-id=") || value.contains("steam://"))) return l;
        else if (key == "Exec") l.command = first_word(value);
        else if (key == "X-Flatpak") l.source = "Flatpak", l.id = value;
        else if (key == "X-SnapInstanceName") l.source = "Snap", l.id = value;
    }
    if (!l.command.empty() && can_run(l.command)) l.name = name;  // otherwise it outlived its app
    return l;
}

std::vector<Launcher> read_launchers() {
    const char* data = std::getenv("XDG_DATA_DIRS");
    std::istringstream places(home() + "/.local/share:" + home() + "/.local/share/flatpak/exports/share:" + (data ? data : "") +
                              ":/usr/local/share:/usr/share:/var/lib/flatpak/exports/share:/var/lib/snapd/desktop");
    std::set<std::string> seen;
    std::vector<Launcher> out;
    for (std::string dir; std::getline(places, dir, ':');) {
        if (dir.empty() || !seen.insert(fs::path(dir).lexically_normal() / "").second) continue;
        std::error_code error;
        for (const auto& e : fs::directory_iterator(dir + "/applications", error))
            if (e.path().extension() == ".desktop")
                if (auto l = read_launcher(e.path()); !l.name.empty()) out.push_back(std::move(l));
    }
    return out;
}

// "Brave Web Browser" from one place is "Brave" from another.
std::string same_name(std::string name) {
    std::ranges::transform(name, name.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; });
    for (std::string_view end : {" web browser", " browser"})
        if (name.ends_with(end)) name.resize(name.size() - end.size());
    return name;
}

std::int64_t newest(const Node& n) {
    std::int64_t t = n.modified;
    for (const auto& c : n.children) t = std::max(t, newest(*c));
    return t;
}

// Works for both kinds, which each have folders, bytes and used.
template <class T>
void measure(T& into, const std::vector<std::string>& folders) {
    Progress p;
    for (const auto& f : folders) {
        const auto tree = scan(f, p);
        into.bytes += tree->size;
        into.used = std::max(into.used, newest(*tree));
    }
}

// systemd names the group of everything the desktop starts after the app it belongs to.
std::string running_groups() {
    std::string all;
    std::error_code error;
    for (const auto& e : fs::directory_iterator("/proc", error))
        if (const auto name = e.path().filename().string(); name[0] >= '1' && name[0] <= '9') all += slurp(e.path() / "cgroup");
    return all;
}

bool is_open(const Launcher& l, const std::string& groups) {
    if (l.source == "Snap") return groups.contains("/snap." + l.id + ".");
    if (l.source == "Flatpak") return groups.contains("/app-flatpak-" + l.id + "-");
    std::string id;
    for (char c : l.id) id += c == '-' ? "\\x2d" : std::string(1, c);
    return groups.contains("/app-" + id + "-") || groups.contains("/app-" + id + "@");
}

std::string how_to_remove(const Launcher& l) {
    if (l.source == "Flatpak") return "flatpak uninstall " + l.id;
    if (l.source == "Snap") return "sudo snap remove " + l.id;
    const auto package = run({"rpm", "-qf", "--qf", "%{name}\n", l.path});
    if (package.code == 0) return "sudo dnf remove " + package.out.substr(0, package.out.find('\n'));
    std::error_code error;
    return "installed by hand in " + tilde(fs::canonical(find_command(l.command), error).parent_path());
}

std::vector<std::string> existing(const std::vector<std::string>& folders) {
    std::vector<std::string> out;
    for (const auto& f : folders)
        if (std::error_code error; fs::is_directory(fs::symlink_status(home() + "/" + f, error))) out.push_back(home() + "/" + f);
    return out;
}

std::vector<std::string> data_folders(const Launcher& l) {
    if (l.source == "Flatpak") return existing({".var/app/" + l.id});
    if (l.source == "Snap") return existing({"snap/" + l.id});
    const auto command = fs::path(l.command).filename().string();
    for (const auto& k : known_apps())
        if (std::ranges::contains(k.commands, command)) return existing(k.folders);
    return {};
}

std::vector<Twin> find_twins(const std::vector<Launcher>& launchers) {
    std::map<std::string, std::map<std::string, const Launcher*>> apps;  // name, then source
    for (const auto& l : launchers) apps[same_name(l.name)].try_emplace(l.source, &l);
    std::vector<Twin> out;
    std::string groups;
    for (const auto& [name, sources] : apps) {
        if (sources.size() < 2) continue;
        if (groups.empty()) groups = running_groups();
        Twin twin{.name = sources.begin()->second->name, .copies = {}};
        for (const auto& [source, l] : sources) {
            Copy copy{.source = source, .remove = how_to_remove(*l), .open = is_open(*l, groups)};
            const auto folders = data_folders(*l);
            measure(copy, folders);
            copy.never_opened = source != "System" && folders.empty();  // these two make a folder on the first run
            twin.copies.push_back(std::move(copy));
        }
        out.push_back(std::move(twin));
    }
    return out;
}

std::vector<std::string> folders_in(const std::string& path) {
    std::vector<std::string> out;
    std::error_code error;
    for (const auto& e : fs::directory_iterator(path, error))
        if (e.is_directory(error) && !e.is_symlink(error)) out.push_back(e.path().filename());
    return out;
}

// Whether a program has a file open in there, whatever that program is called.
bool in_use(const std::string& folder) {
    std::error_code error;
    for (const auto& process : fs::directory_iterator("/proc", error)) {
        std::error_code denied;
        for (const auto& file : fs::directory_iterator(process.path() / "fd", denied))
            if (fs::read_symlink(file.path(), denied).string().starts_with(folder + "/")) return true;
    }
    return false;
}

}  // namespace

std::uint64_t LeftoverReport::total() const {
    std::uint64_t sum = 0;
    for (const auto& l : left) sum += l.bytes;
    return sum;
}

LeftoverReport find_leftovers() {
    LeftoverReport r;
    const auto launchers = read_launchers();
    r.twice = find_twins(launchers);

    if (const auto ids = folders_in(home() + "/.var/app"); !ids.empty()) {
        const auto installed = run({"flatpak", "list", "--app", "--columns=application"});
        if (installed.code == 0) {
            const auto lines = split(installed.out, '\n');
            for (const auto& id : ids)
                if (!std::ranges::contains(lines, id)) r.left.push_back({.name = id, .source = "Flatpak", .folders = existing({".var/app/" + id})});
        } else {
            r.problem = "Flatpak did not answer, so what its removed apps left is not shown.";
        }
    }
    for (const auto& name : folders_in(home() + "/snap"))
        if (access(("/var/lib/snapd/snap/" + name).c_str(), F_OK) != 0 && access(("/snap/" + name).c_str(), F_OK) != 0)
            r.left.push_back({.name = name + "-snap", .source = "Snap", .folders = existing({"snap/" + name})});
    for (const auto& k : known_apps()) {
        const bool installed = std::ranges::any_of(k.commands, can_run) || std::ranges::any_of(launchers, [&](const Launcher& l) {
            return l.source == "System" && std::ranges::contains(k.commands, fs::path(l.command).filename().string());
        });
        if (auto folders = existing(k.folders); !installed && !folders.empty())
            r.left.push_back({.name = k.name, .source = "System", .folders = std::move(folders)});
    }
    for (auto& l : r.left) measure(l, l.folders);
    std::erase_if(r.left, [](const Leftover& l) { return l.bytes < WORTH_SHOWING; });
    std::ranges::sort(r.left, std::greater{}, &Leftover::bytes);
    return r;
}

std::string move_to_trash(const Leftover& l) {
    std::error_code error;
    for (const auto& f : l.folders) {
        // A link on the way could lead to files that belong to something else.
        if (fs::canonical(f, error) != fs::canonical(home(), error) / fs::path(f).lexically_relative(home())) return tilde(f) + " is a link to somewhere else";
        if (in_use(f)) return "a program is using " + tilde(f);
    }
    for (const auto& f : l.folders)
        if (const auto moved = run({"gio", "trash", f}, 60000, true); moved.code != 0)
            return moved.code < 0 ? "gio, which moves things to the trash, did not run" : moved.out.substr(0, moved.out.find('\n'));
    return {};
}

}  // namespace pc
