// Measuring folders, finding what can go, and emptying caches safely.
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace pc {

struct Node {
    std::string name;
    std::uint64_t size{};
    std::uint64_t files{};
    std::int64_t modified{};
    bool folder{};
    Node* parent{};
    std::vector<std::unique_ptr<Node>> children;  // largest first; folders and files over 1 MB
    std::uint64_t small_size{}, small_files{};    // everything else directly inside
};

struct Progress {
    std::atomic<std::uint64_t> files{}, bytes{};
    std::atomic<bool> stop{};
};

// Measures a folder with several threads. Stays on one file system, never follows links.
std::unique_ptr<Node> scan(const std::string& root, Progress& progress);
std::string path_of(const Node& node);  // the root's name is its full path

struct Cache {
    std::string name;
    std::vector<std::string> folders;  // inside the home folder
    std::string program;               // part of the path of the program using it
    std::string note;
};
const std::vector<Cache>& caches();
bool in_use(const Cache& c);

struct CacheUse {
    const Cache* cache{};
    std::uint64_t bytes{};
    bool running{};
};
struct Candidate {
    std::string path;
    std::uint64_t bytes{};
    std::string note;
};
struct CleanReport {
    std::vector<CacheUse> caches;     // this tool may empty these
    std::vector<Candidate> look;      // only shown, never deleted
    std::uint64_t total() const;
};
CleanReport find_cleanable(const Node& home_tree);
std::uint64_t cache_size(const Cache& c);

struct Emptied {
    std::uint64_t removed{}, failed{};
    std::string refused;  // why nothing was touched
};
// Permanently deletes everything inside the cache's folders.
Emptied empty_cache(const Cache& c, std::atomic<std::uint64_t>& removed);

}  // namespace pc
