// The shared scratch's walk for WindowScratchTrace.tla: one SharedScratch (core/window/shared_scratch.h) with a bound
// of 2 bytes, used by three slots in a seeded walk. A slot that holds a lease releases it; any other asks for 1 to 3
// bytes (3 is past the bound). After each action it records what the code says: holder(), each slot's lease, and
// capacity(). --faulty-nocas walks a scratch that hands the buffer to a slot that asks while another holds it, which
// the trace check must reject.
#include <string>
#include <vector>

#include "walk.h"
#include "window/shared_scratch.h"

using nexus::core::platform::Code;
using nexus::core::platform::Status;
using nexus::core::window::SharedScratch;

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    const bool nocas = args.faulty == "nocas";
    if (!args.faulty.empty() && !nocas) return 2;
    walk::Random random(args.seed);
    SharedScratch scratch(2);
    SharedScratch::Lease leases[3];
    bool fake[3] = {false, false, false};       // --faulty-nocas: "held" with the buffer another slot's
    SharedScratch::SlotId fake_holder = SharedScratch::kFree;
    auto held_by = [&]() -> SharedScratch::SlotId { return fake_holder != SharedScratch::kFree ? fake_holder : scratch.holder(); };
    auto using_ = [&](int i) { return leases[i].held() || fake[i]; };
    std::vector<std::string> records;
    auto emit = [&](const std::string& op, int s, unsigned n) {
        records.push_back("[op |-> \"" + op + "\", s |-> " + std::to_string(s) + ", n |-> " + std::to_string(n) +
                          ", held |-> " + std::to_string(held_by()) + ", leased |-> <<" + walk::boolean(using_(0)) + ", " +
                          walk::boolean(using_(1)) + ", " + walk::boolean(using_(2)) + ">>, cap |-> " +
                          std::to_string(scratch.capacity()) + "]");
    };
    emit("start", 0, 0);
    for (int step = 0; step < args.steps; ++step) {
        const int i = static_cast<int>(random.below(3));
        const SharedScratch::SlotId slot = static_cast<SharedScratch::SlotId>(i + 1);
        if (using_(i)) {
            if (fake[i]) {
                fake[i] = false;
                fake_holder = SharedScratch::kFree;
            }
            leases[i].release();
            emit("release", i + 1, 0);
            continue;
        }
        const unsigned n = 1u + random.below(3);
        const Status st = scratch.acquire(slot, n, leases[i]);
        if (st.ok()) {
            leases[i].data()[n - 1] = static_cast<std::uint8_t>(slot);
        } else if (st.code == Code::busy) {
            if (nocas) {
                fake[i] = true;
                fake_holder = slot;
            }
        } else if (st.code != Code::too_long) {
            std::fprintf(stderr, "acquire: %s\n", st.what.c_str());
            return 1;
        }
        emit("acquire", i + 1, n);
    }
    return walk::write(args.out, "WindowScratchTraceData", records, "") ? 0 : 1;
}
