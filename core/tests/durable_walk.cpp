// durable_replace's walk for CoreDurableTrace.tla: version after version of one file, each written through
// internal::durable_replace_until and stopped at a random step (as a process that died there; then the same version
// is written again) or run whole. A record per step the code reports it completed (durable_replace_until's `seen`,
// so a step the code skips is missing from the trace); after each call, what a reader finds (the target's version, -1
// for not whole; whether the temporary is there), which Matches checks on the call's last record. --faulty-inplace walks a writer that truncates the target where it is and dies, which the check must reject.
#include <filesystem>
#include <fstream>

#include "platform/internal.h"
#include "walk.h"

using namespace nexus::core::platform;
namespace fs = std::filesystem;

namespace {

std::string block(int v) { return "v" + std::to_string(v) + ";"; }
std::string content(int v) { return block(v) + block(v); }

int version_found() {
    std::string bytes;
    if (!read_file("target", 1 << 20, bytes).ok() || bytes.empty() || bytes.size() % 2 != 0) return -1;
    std::string half = bytes.substr(0, bytes.size() / 2);
    if (half != bytes.substr(bytes.size() / 2) || half.size() < 3 || half[0] != 'v' || half.back() != ';') return -1;
    return std::atoi(half.c_str() + 1);
}

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    const bool inplace = args.faulty == "inplace";
    if (!args.faulty.empty() && !inplace) return 2;
    fs::remove("target");
    fs::remove(internal::temp_path("target"));
    const std::string first = content(0);
    if (!durable_replace("target", first.data(), first.size()).ok()) return 1;

    walk::Random random(args.seed);
    std::vector<std::string> records;
    auto emit = [&](const std::string& op, bool observed) {
        records.push_back("[op |-> \"" + op + "\", observed |-> " + walk::boolean(observed) + ", target |-> " +
                          std::to_string(version_found()) + ", temp |-> " +
                          walk::boolean(fs::exists(internal::temp_path("target"))) + "]");
    };
    emit("start", true);
    static const char* steps[] = {"", "open", "write", "sync", "close", "rename", "syncdir"};
    int version = 1, opens = 0, deaths = 0;
    while (static_cast<int>(records.size()) - 1 < args.steps) {
        int stop = static_cast<int>(random.below(9));  // 1..5: die after that step; else run whole
        if (stop > internal::rename_temp) stop = 0;
        const std::string bytes = content(version);
        std::vector<int> taken;  // the steps the code itself reports, as it completes each
        Status s = internal::durable_replace_until("target", bytes.data(), bytes.size(), stop,
                                                   [](int step, void* into) { static_cast<std::vector<int>*>(into)->push_back(step); },
                                                   &taken);
        if (stop == 0 && !s.ok()) {
            std::fprintf(stderr, "durable_replace: %s\n", s.what.c_str());
            return 1;
        }
        ++opens;
        for (std::size_t i = 0; i < taken.size(); ++i) {
            int step = taken[i];
            if (step < internal::open_temp || step > internal::sync_dir) {
                std::fprintf(stderr, "durable_replace reported step %d\n", step);
                return 1;
            }
            emit(steps[step], stop == 0 && i + 1 == taken.size());
        }
        if (stop != 0) {
            emit("die", true);
            ++deaths;
        } else {
            ++version;
        }
    }
    if (inplace) {
        // The faulty writer, last: the target truncated where it is, then death.
        std::ofstream("target", std::ios::binary | std::ios::trunc).close();
        emit("open", false);
        emit("die", true);
        ++opens;
        ++deaths;
    }
    const std::string bounds = "TraceMaxVersion == " + std::to_string(version + 1) + "\nTraceMaxCrashes == " +
                               std::to_string(deaths + 1) + "\nTraceMaxFiles == " + std::to_string(opens + 3) + "\n";
    return walk::write(args.out, "CoreDurableTraceData", records, bounds) ? 0 : 1;
}
