// The lock's walk for CoreLockTrace.tla: three Locks on one path (as three processes would hold them: flock and
// LockFileEx lock per open file), driven in a seeded walk. --faulty-noflock walks a lock that only opens the file and
// never locks it, which the trace check must reject.
#include <filesystem>

#include "platform/platform.h"
#include "walk.h"

using namespace nexus::core::platform;

namespace {

struct Holder {
    Lock lock;
    bool fake = false;  // --faulty-noflock: "held" with nothing locked
    bool held() const { return lock.held() || fake; }
};

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    const bool noflock = args.faulty == "noflock";
    if (!args.faulty.empty() && !noflock) return 2;
    std::filesystem::remove("lock");
    walk::Random random(args.seed);
    Holder procs[3];
    std::vector<std::string> records;
    auto emit = [&](const std::string& op, int p) {
        records.push_back("[op |-> \"" + op + "\", p |-> " + std::to_string(p) + ", held |-> <<" +
                          walk::boolean(procs[0].held()) + ", " + walk::boolean(procs[1].held()) + ", " +
                          walk::boolean(procs[2].held()) + ">>]");
    };
    emit("start", 0);
    for (int step = 0; step < args.steps; ++step) {
        int p = static_cast<int>(random.below(3));
        Holder& h = procs[p];
        unsigned choice = random.below(10);
        if (choice >= 8) {
            // The process dies: the OS closes its descriptor. Then a new one starts in its place.
            h.lock.abandon_for_test();
            h.fake = false;
            emit("crash", p + 1);
            emit("restart", p + 1);
        } else if (h.held()) {
            h.lock.release();
            h.fake = false;
            emit("release", p + 1);
        } else {
            emit("open", p + 1);
            if (noflock) {
                h.fake = true;
            } else {
                Status s = Lock::try_acquire("lock", h.lock);
                if (!s.ok() && s.code != Code::busy) {
                    std::fprintf(stderr, "try_acquire: %s\n", s.what.c_str());
                    return 1;
                }
            }
            emit("flock", p + 1);
        }
    }
    return walk::write(args.out, "CoreLockTraceData", records, "") ? 0 : 1;
}
