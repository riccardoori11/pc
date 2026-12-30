#include "disk.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <condition_variable>
#include <cstdlib>
#include <ctime>
#include <format>
#include <mutex>
#include <set>
#include <string_view>
#include <thread>

#include "base.hpp"

namespace pc {

namespace {

constexpr std::uint64_t MB = 1 << 20;

bool is_dot(const char* n) { return n[0] == '.' && (!n[1] || (n[1] == '.' && !n[2])); }

class Scan {
public:
    Scan(Node& root, Progress& p) : progress_{p} {
        struct stat st{};
        if (lstat(root.name.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) return;
        device_ = st.st_dev;
        work_.push_back(&root);
        pending_ = 1;
        std::vector<std::jthread> threads;
        const unsigned n = std::clamp(std::thread::hardware_concurrency(), 2u, 8u);
        for (unsigned i = 0; i < n; ++i) threads.emplace_back([this] { worker(); });
    }

private:
    void worker() {
        while (true) {
            Node* node;
            {
                std::unique_lock lock(mutex_);
                ready_.wait(lock, [this] { return !work_.empty() || pending_ == 0; });
                if (work_.empty()) return;
                node = work_.back();
                work_.pop_back();
            }
            std::vector<Node*> found;
            if (!progress_.stop) list(*node, found);
            std::lock_guard lock(mutex_);
            pending_ += found.size();
            --pending_;
            work_.insert(work_.end(), found.begin(), found.end());
            if (pending_ == 0 || !found.empty()) ready_.notify_all();
        }
    }

    // Only the thread holding this folder touches its node, so no locking here.
    void list(Node& node, std::vector<Node*>& found) {
        const int fd = open(path_of(node).c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0) return;
        DIR* dir = fdopendir(fd);
        if (!dir) {
            close(fd);
            return;
        }
        std::uint64_t files = 0, bytes = 0;
        while (const dirent* e = readdir(dir)) {
            struct stat st;
            if (is_dot(e->d_name) || fstatat(fd, e->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
            if (S_ISDIR(st.st_mode)) {
                if (st.st_dev != device_) continue;
                auto child = std::make_unique<Node>();
                child->name = e->d_name;
                child->folder = true;
                child->modified = st.st_mtime;
                child->parent = &node;
                found.push_back(child.get());
                node.children.push_back(std::move(child));
                continue;
            }
            if (st.st_nlink > 1) {  // several names for one file: count it once
                std::lock_guard lock(links_mutex_);
                if (!links_.insert(st.st_ino).second) continue;
            }
            const auto size = static_cast<std::uint64_t>(st.st_blocks) * 512;
            ++files, bytes += size;
            if (size >= MB) {
                auto child = std::make_unique<Node>();
                child->name = e->d_name;
                child->size = size;
                child->files = 1;
                child->modified = st.st_mtime;
                child->parent = &node;
                node.children.push_back(std::move(child));
            } else {
                node.small_size += size;
                ++node.small_files;
            }
        }
        closedir(dir);
        progress_.files += files;
        progress_.bytes += bytes;
    }

    Progress& progress_;
    dev_t device_{};
    std::mutex mutex_, links_mutex_;
    std::condition_variable ready_;
    std::vector<Node*> work_;
    std::size_t pending_{};
    std::set<ino_t> links_;
};

void add_up(Node& n) {
    if (!n.folder) return;
    n.size = n.small_size;
    n.files = n.small_files;
    for (auto& c : n.children) {
        add_up(*c);
        n.size += c->size;
        n.files += c->files;
    }
    std::ranges::sort(n.children, std::greater{}, [](const auto& c) { return c->size; });
}

const Node* find(const Node& root, std::string_view path) {
    const Node* at = &root;
    for (auto part : split(path, '/')) {
        auto it = std::ranges::find(at->children, part, [](const auto& c) { return std::string_view(c->name); });
        if (it == at->children.end()) return nullptr;
        at = it->get();
    }
    return at;
}

bool is_installer(std::string_view name) {
    for (auto end : {".rpm", ".deb", ".AppImage", ".exe", ".msi", ".iso", ".ova"})
        if (name.ends_with(end)) return true;
    return false;
}

void find_candidates(const Node& n, int depth, bool downloads, std::vector<Candidate>& out) {
    static const std::set<std::string, std::less<>> build{"node_modules", "target", ".lake", ".venv", "venv"};
    for (const auto& c : n.children) {
        if (c->folder) {
            if (build.contains(c->name)) {
                if (c->size >= 10 * MB) out.push_back({path_of(*c), c->size, "build files, slow to rebuild"});
            } else if (depth < 6 && !c->name.starts_with('.') && !(depth == 0 && c->name == "snap")) {
                find_candidates(*c, depth + 1, downloads || (depth == 0 && c->name == "Downloads"), out);
            }
            continue;
        }
        const bool installer = downloads && is_installer(c->name);
        if (c->size >= 100 * MB || (installer && c->size >= 10 * MB))
            out.push_back({path_of(*c), c->size, std::format("{}, {}", installer ? "installer" : "large file",
                                                              ago(c->modified))});
    }
}

// Works relative to open folders and refuses links, so it cannot be led elsewhere.
void empty_folder(int fd, Emptied& r, std::atomic<std::uint64_t>& removed) {
    DIR* dir = fdopendir(fd);
    if (!dir) {
        close(fd);
        ++r.failed;
        return;
    }
    std::vector<std::string> names;
    while (const dirent* e = readdir(dir))
        if (!is_dot(e->d_name)) names.emplace_back(e->d_name);
    for (const auto& name : names) {
        struct stat st;
        if (fstatat(fd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
        const bool folder = S_ISDIR(st.st_mode);
        if (folder) {
            const int sub = openat(fd, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (sub >= 0) empty_folder(sub, r, removed);
        }
        if (unlinkat(fd, name.c_str(), folder ? AT_REMOVEDIR : 0) == 0) {
            if (!folder) ++r.removed, ++removed;
        } else {
            ++r.failed;
        }
    }
    closedir(dir);
}

std::string real(const std::string& path) {
    char* p = realpath(path.c_str(), nullptr);
    std::string out = p ? p : "";
    std::free(p);
    return out;
}

}  // namespace

std::string path_of(const Node& n) {
    if (!n.parent) return n.name;
    auto up = path_of(*n.parent);
    if (!up.ends_with('/')) up += '/';
    return up + n.name;
}

std::unique_ptr<Node> scan(const std::string& root, Progress& progress) {
    auto node = std::make_unique<Node>();
    node->name = root;
    node->folder = true;
    { Scan s(*node, progress); }
    add_up(*node);
    return node;
}

const std::vector<Cache>& caches() {
    static const std::vector<Cache> all{
        {"crash-reports", {".cache/drkonqi/crashes"}, "", "old KDE crash reports, only useful for filing bugs"},
        {"spotify-snap", {"snap/spotify/common/.cache/spotify/Data"}, "/snap/spotify/", "songs, fetched again on demand"},
        {"spotify-flatpak", {".var/app/com.spotify.Client/cache/spotify/Data"}, "/app/extra/share/spotify/", "songs, fetched again on demand"},
        {"discord", {".config/discord/Cache", ".config/discord/Code Cache"}, "/Discord", "images and videos, fetched again on demand"},
        {"firefox", {".cache/mozilla"}, "/firefox", "web cache; history and logins stay"},
        {"chrome", {".cache/google-chrome"}, "/google/chrome/", "web cache; history and logins stay"},
        {"brave", {".cache/BraveSoftware"}, "/brave", "web cache; history and logins stay"},
        {"npm", {".npm/_cacache", ".npm/_npx"}, "", "downloaded packages, fetched again on demand"},
        {"pip", {".cache/pip"}, "", "downloaded packages, fetched again on demand"},
        {"thumbnails", {".cache/thumbnails"}, "", "file previews, made again on demand"},
    };
    return all;
}

bool in_use(const Cache& c) {
    if (c.program.empty()) return false;
    bool found = false;
    DIR* proc = opendir("/proc");
    if (!proc) return true;  // cannot tell, so assume the worst
    while (const dirent* e = readdir(proc)) {
        if (e->d_name[0] < '1' || e->d_name[0] > '9') continue;
        char buf[4096];
        const ssize_t n = readlink(("/proc/" + std::string(e->d_name) + "/exe").c_str(), buf, sizeof buf);
        if (n > 0 && std::string_view(buf, static_cast<std::size_t>(n)).contains(c.program)) {
            found = true;
            break;
        }
    }
    closedir(proc);
    return found;
}

std::uint64_t CleanReport::total() const {
    std::uint64_t sum = 0;
    for (const auto& c : caches) sum += c.bytes;
    return sum;
}

CleanReport find_cleanable(const Node& tree) {
    CleanReport r;
    for (const auto& c : caches()) {
        std::uint64_t bytes = 0;
        for (const auto& f : c.folders)
            if (const Node* n = find(tree, f)) bytes += n->size;
        if (bytes >= MB) r.caches.push_back({&c, bytes, in_use(c)});
    }
    std::ranges::sort(r.caches, std::greater{}, &CacheUse::bytes);
    find_candidates(tree, 0, false, r.look);
    std::ranges::sort(r.look, std::greater{}, &Candidate::bytes);
    return r;
}

std::uint64_t cache_size(const Cache& c) {
    std::uint64_t bytes = 0;
    Progress p;
    for (const auto& f : c.folders) bytes += scan(home() + "/" + f, p)->size;
    return bytes;
}

Emptied empty_cache(const Cache& c, std::atomic<std::uint64_t>& removed) {
    Emptied r;
    if (in_use(c)) {
        r.refused = "close the app first";
        return r;
    }
    std::vector<std::string> folders;
    for (const auto& f : c.folders) {
        const std::string path = home() + "/" + f;
        if (access(path.c_str(), F_OK) != 0) continue;
        // A link anywhere on the way could point at files that are not a cache.
        if (real(path) != real(home()) + "/" + f) {
            r.refused = "its folder is a link to somewhere else";
            return r;
        }
        folders.push_back(path);
    }
    for (const auto& path : folders) {
        const int fd = open(path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0) ++r.failed;
        else empty_folder(fd, r, removed);
    }
    return r;
}

}  // namespace pc
