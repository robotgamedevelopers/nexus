// Row 1.16 part 2b: the rig the committed definition loader's unit test, its trace walk and the engine's functional
// case share. A made-up home checkout answered in memory (no git, no process, no clock): the walled runner's process
// backend reads the git command out of the walled argv and answers it as git would for that checkout, and records
// every argv it was handed so a test can see each run went through the seat's wall.
#pragma once

#include "app/engine/walled_runner.h"

#include <atomic>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace committed_rig {

namespace engine = nexus::app::engine;
namespace cp = nexus::core::platform;

inline constexpr const char* kWallExec = "/stand-in/nexus-wall-exec";
inline constexpr const char* kRevision = "0123456789abcdef0123456789abcdef01234567";

// The stand-in wall: the runner's argv behind a marker naming the seat, so a test sees each run was walled as whom.
class StandInWall final : public engine::SeatWallBuilder {
public:
    cp::Status wrap_seat_argv(const engine::SeatWallRequest& req, std::vector<std::string>& argv,
                              std::vector<std::string>&, std::vector<int>&) const override {
        std::vector<std::string> wrapped{kWallExec, "--seat", req.seat_name, "--"};
        wrapped.insert(wrapped.end(), argv.begin(), argv.end());
        argv = std::move(wrapped);
        return cp::Status{};
    }
};

// One home checkout as git answers for it: its top level, HEAD's commit, and its committed files (name -> mode, text).
struct Checkout {
    std::string top;  // what rev-parse --show-toplevel prints
    bool has_head = true;
    std::map<std::string, std::pair<std::string, std::string>> files;
    // Forced outcomes for one git subcommand ("rev-parse", "ls-tree", "cat-file -s", "cat-file blob"): exit status.
    std::map<std::string, int> fail;
};

// Answers each walled git run from the checkout its -C names.
class GitBackend final : public engine::WalledProcessBackend {
public:
    std::map<std::string, Checkout> checkouts;
    std::vector<std::vector<std::string>> argvs;
    bool time_out_next = false;
    bool cut_next = false;

    cp::Status execute(const engine::WalledPreparedSpawn& prepared,
                       const std::vector<std::pair<std::string, nexus::app::vault::SecretBytes>>&, std::uint64_t,
                       const std::atomic<bool>&, const engine::WalledBackendCallbacks& callbacks,
                       engine::WalledBackendOutcome& out) override {
        argvs.push_back(prepared.argv);
        if (callbacks.on_spawned) callbacks.on_spawned();
        out.launched = true;
        if (time_out_next) {
            time_out_next = false;
            out.timed_out = true;
            out.signaled = true;
            return cp::Status{};
        }
        std::string text;
        out.exit_code = answer(prepared.argv, text);
        if (cut_next) {
            cut_next = false;
            text.assign(nexus::app::drivers::kMaxStartupContextBytes + 64, 'x');
        }
        if (!text.empty() && callbacks.on_raw_chunk) callbacks.on_raw_chunk(engine::WalledStreamKind::Stdout, text);
        return cp::Status{};
    }

private:
    int answer(const std::vector<std::string>& argv, std::string& text) {
        std::size_t c = 0;
        while (c < argv.size() && argv[c] != "-C") ++c;
        if (c + 2 >= argv.size()) return 129;
        const auto co = checkouts.find(argv[c + 1]);
        if (co == checkouts.end()) return 128;
        const Checkout& k = co->second;
        const std::vector<std::string> args(argv.begin() + static_cast<std::ptrdiff_t>(c + 2), argv.end());
        auto failed = [&](const char* key) {
            const auto f = k.fail.find(key);
            return f == k.fail.end() ? 0 : f->second;
        };
        if (args.size() == 2 && args[0] == "rev-parse" && args[1] == "--show-toplevel") {
            if (int e = failed("rev-parse")) return e;
            text = k.top + "\n";
            return 0;
        }
        if (args.size() == 3 && args[0] == "rev-parse" && args[1] == "--verify" && args[2] == "HEAD^{commit}") {
            if (!k.has_head) return 128;
            text = std::string(kRevision) + "\n";
            return 0;
        }
        if (args.size() == 5 && args[0] == "ls-tree" && args[1] == "-z" && args[2] == kRevision && args[3] == "--") {
            if (int e = failed("ls-tree")) return e;
            const auto f = k.files.find(args[4]);
            if (f != k.files.end()) {
                const bool tree = f->second.first == "040000";
                text = f->second.first + (tree ? " tree " : " blob ") + std::string(40, 'b') + "\t" + args[4] +
                       std::string(1, '\0');
            }
            return 0;
        }
        if (args.size() == 3 && args[0] == "cat-file" && (args[1] == "-s" || args[1] == "blob")) {
            const std::string prefix = std::string(kRevision) + ":";
            if (args[2].rfind(prefix, 0) != 0) return 128;
            const auto f = k.files.find(args[2].substr(prefix.size()));
            if (f == k.files.end()) return 128;
            if (args[1] == "-s") {
                if (int e = failed("cat-file -s")) return e;
                text = std::to_string(f->second.second.size()) + "\n";
            } else {
                if (int e = failed("cat-file blob")) return e;
                text = f->second.second;
            }
            return 0;
        }
        return 129;
    }
};

// The git commands one run was: what follows `git -C <home>` in its walled argv.
inline std::vector<std::string> git_args_of(const std::vector<std::string>& argv) {
    std::size_t c = 0;
    while (c < argv.size() && argv[c] != "-C") ++c;
    if (c + 2 > argv.size()) return {};
    return std::vector<std::string>(argv.begin() + static_cast<std::ptrdiff_t>(c + 2), argv.end());
}

}  // namespace committed_rig
