#include "update.hpp"

#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <print>
#include <string>
#include <thread>
#include <vector>

#include "base.hpp"

namespace pc {

namespace {

constexpr int SECOND = 1000;

// Names the step while it runs, then says how it went, with the command's output if it failed.
bool step(const char* name, const std::vector<std::string>& argv, int timeout_ms, bool colors) {
    std::print("{}... ", name);
    std::fflush(stdout);
    const auto r = run(argv, timeout_ms, true);
    const bool ok = r.code == 0;
    const char* word = ok ? "done" : "failed";
    if (colors) std::println("\x1b[{}m{}\x1b[0m", ok ? 32 : 31, word);
    else std::println("{}", word);
    if (!ok) std::println("{}", r.code < 0 ? argv[0] + " could not start, or took too long" : r.out);
    return ok;
}

}  // namespace

int update(bool colors) {
    const std::string source = PC_SOURCE_DIR, build = source + "/build";
    std::error_code error;
    const auto program = std::filesystem::read_symlink("/proc/self/exe", error);
    if (program.parent_path().filename() != "bin") {
        std::println(stderr, "pc update: this copy is not installed. Install it first with: cmake --install {} --prefix ~/.local", tilde(build));
        return 1;
    }
    if (access((source + "/.git").c_str(), F_OK) != 0) {
        std::println(stderr, "pc update: pc was built from {}, which is not a git checkout any more", tilde(source));
        return 1;
    }
    const auto git = [&](std::vector<std::string> args) {
        args.insert(args.begin(), {"git", "-C", source});
        return args;
    };

    // Long enough to type a passphrase, if the server wants one.
    if (!step("Looking for changes", git({"fetch", "--quiet"}), 120 * SECOND, colors)) return 1;
    const auto incoming = run(git({"log", "--format=  %h %s", "HEAD..@{upstream}"}));
    if (incoming.code != 0) {
        std::println(stderr, "pc update: the branch in {} does not follow one on a server", tilde(source));
        return 1;
    }
    if (!incoming.out.empty()) {
        std::print("{}", incoming.out);
        // Only ever moves forward: git stops here rather than touch work that is not on the server.
        if (!step("Getting them", git({"merge", "--ff-only", "--no-autostash", "--quiet", "@{upstream}"}), 60 * SECOND, colors)) return 1;
    }
    if (!run(git({"status", "--porcelain", "--untracked-files=no"})).out.empty())
        std::println("Including your own uncommitted changes in {}", tilde(source));

    const auto jobs = std::to_string(std::max(1u, std::thread::hardware_concurrency()));
    if (!step("Preparing", {"cmake", "-S", source, "-B", build}, 60 * SECOND, colors) ||
        !step("Building", {"cmake", "--build", build, "--parallel", jobs}, 600 * SECOND, colors)) {
        std::println("The installed pc has not changed.");
        return 1;
    }
    const bool same = slurp(build + "/pc") == slurp(program);
    const auto prefix = program.parent_path().parent_path().string();
    if (!step("Installing", {"cmake", "--install", build, "--prefix", prefix}, 60 * SECOND, colors)) return 1;
    std::println("{}", same && incoming.out.empty() ? "pc was already up to date." : "pc is updated.");
    return 0;
}

}  // namespace pc
