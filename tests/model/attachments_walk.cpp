// Drives the real nexus::PromptAttachments with a seeded random walk and writes the trace as a TLA+ module
// (PromptAttachmentsTraceData.tla) for models/PromptAttachmentsTrace.tla, under which TLC checks that the trace is a
// behaviour of models/PromptAttachments.tla.
//
//   attachments_walk <seed> <steps> [--faulty-sends-loading | --faulty-drops | --faulty-locked] <out.tla>
//
// Around the attachments stand stand-ins for what FrameHost runs: the loads off the frame thread, each of which ends
// once, ready or failed, at a time drawn from the seed and whatever became of its attachment (removed, cancelled by the
// lock); and the upload a send starts, one at a time, received or failed. Pastes go into two tabs, as
// PromptAttachmentsTrace.cfg says. Each record holds the step (op, tab, id, whether a load was ready) and the state
// after it: the list, the lock, and the attachments uploading and delivered.
//
// The walk is a pure function of its arguments: its random numbers come from the seed (splitmix64), never from the
// clock or the OS.
//
// --faulty-sends-loading walks attachments whose send takes a loading one too. --faulty-drops walks one whose send
// clears the tab's strip, so a loading attachment is neither sent nor carried over. --faulty-locked walks one whose lock
// leaves loads running and stages what they bring. TLC must reject each one's traces; that is the negative check that
// shows the binding can fail.

#include "attachments.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

namespace {

using nexus::Attachment;
using nexus::AttachmentState;
using nexus::PromptAttachments;

enum class Fault { None, SendsLoading, Drops, Locked };

// The attachments under test, with a fault laid over the real ones when one is asked for.
constexpr std::size_t kBudget = 6;

struct Under {
    PromptAttachments real{kBudget};
    Fault fault = Fault::None;
    bool fakeLocked = false;    // --faulty-locked: the lock as the faulty code keeps it, the real one never locked

    bool locked() const { return fault == Fault::Locked ? fakeLocked : real.locked(); }
    std::uint64_t begin(std::size_t tab, std::size_t size) {
        if (fault == Fault::Locked && fakeLocked) return 0;
        return real.begin(tab, "pasted.txt", size, "over the budget");
    }
    void lock() {
        if (fault == Fault::Locked) fakeLocked = true;
        else real.lock();
    }
    void unlock() {
        if (fault == Fault::Locked) fakeLocked = false;
        else real.unlock();
    }
    std::vector<Attachment> take(std::size_t tab) {
        if (fault == Fault::None || fault == Fault::Locked) return real.take(tab);
        std::vector<Attachment> taken;
        for (const auto* a : real.of(tab)) {
            if (fault == Fault::SendsLoading || a->state == AttachmentState::Ready) taken.push_back(*a);
        }
        std::vector<std::uint64_t> ids;
        for (const auto* a : real.of(tab)) ids.push_back(a->id);
        for (const auto id : ids) real.remove(id);
        return taken;
    }
};

struct Rng {
    std::uint64_t state;
    std::uint64_t next() {
        std::uint64_t z = (state += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    std::size_t below(std::size_t n) { return static_cast<std::size_t>(next() % n); }
};

const char* stateName(AttachmentState s) {
    switch (s) {
    case AttachmentState::Loading: return "loading";
    case AttachmentState::Ready: return "ready";
    case AttachmentState::Failed: return "failed";
    }
    return "?";
}

std::string entries(const std::vector<const Attachment*>& list) {
    std::string out = "<<";
    for (std::size_t i = 0; i < list.size(); ++i) {
        out += std::string(i ? ", " : "") + "[id |-> " + std::to_string(list[i]->id) + ", tab |-> " +
            std::to_string(list[i]->tab) + ", st |-> \"" + stateName(list[i]->state) + "\"]";
    }
    return out + ">>";
}

std::string entries(const std::vector<Attachment>& list) {
    std::vector<const Attachment*> ptrs;
    for (const auto& a : list) ptrs.push_back(&a);
    return entries(ptrs);
}

std::string record(const char* op, std::size_t tab, std::uint64_t id, bool ok, const Under& under,
                   const std::vector<Attachment>& uploading, const std::vector<Attachment>& delivered,
                   std::size_t size = 0) {
    std::vector<const Attachment*> list;
    for (const auto& a : under.real.all()) list.push_back(&a);
    return std::string("[op |-> \"") + op + "\", tab |-> " + std::to_string(tab) + ", id |-> " + std::to_string(id) +
        ", size |-> " + std::to_string(size) + ", ok |-> " + (ok ? "TRUE" : "FALSE") + ", list |-> " + entries(list) + ", locked |-> " +
        (under.locked() ? "TRUE" : "FALSE") + ", uploading |-> " + entries(uploading) + ", delivered |-> " +
        entries(delivered) + "]";
}

int walk(std::uint64_t seed, std::uint64_t steps, Fault fault, const char* path) {
    Rng rng{seed};
    Under under;
    under.fault = fault;
    std::vector<std::uint64_t> inflight;        // loads running, in no order
    std::vector<std::size_t> sizeOf{0};         // each paste's size, by id
    std::vector<Attachment> uploading, delivered;
    std::vector<std::string> records{record("init", 0, 0, false, under, uploading, delivered)};
    std::size_t carried = 0, dropped = 0, cancelled = 0, restored = 0, readyLoads = 0, overBudget = 0;
    while (records.size() <= steps) {
        switch (rng.below(16)) {
        case 0: case 1: case 2: case 3: {
            const std::size_t tab = 1 + rng.below(2);
            const std::size_t size = 1 + rng.below(3);
            const auto id = under.begin(tab, size);
            if (id == 0) {
                records.push_back(record("refused", tab, 0, false, under, uploading, delivered));
                break;
            }
            sizeOf.resize(id + 1);
            sizeOf[id] = size;
            // Over the budget: listed failed at once, and no load runs (FrameHost never queues it).
            if (under.real.isLoading(id)) inflight.push_back(id);
            else ++overBudget;
            records.push_back(record("paste", tab, id, false, under, uploading, delivered, size));
            break;
        }
        case 4: case 5: case 6: case 7: {
            if (inflight.empty()) break;
            const auto at = rng.below(inflight.size());
            const auto id = inflight[at];
            inflight.erase(inflight.begin() + static_cast<std::ptrdiff_t>(at));
            const bool ok = rng.below(4) != 0;
            const bool heard = ok ? under.real.finish(id, std::make_shared<const std::string>(sizeOf[id], 'b'))
                                  : under.real.fail(id, "the read failed");
            if (heard && ok) ++readyLoads;
            if (!heard) ++dropped;
            records.push_back(record("load", 0, id, ok, under, uploading, delivered));
            break;
        }
        case 8: {
            const auto& all = under.real.all();
            if (all.empty()) break;
            const auto id = all[rng.below(all.size())].id;
            under.real.remove(id);
            records.push_back(record("remove", 0, id, false, under, uploading, delivered));
            break;
        }
        case 9: {
            const auto before = under.real.all().size();
            under.lock();
            cancelled += before - under.real.all().size();
            records.push_back(record("lock", 0, 0, false, under, uploading, delivered));
            break;
        }
        case 10: case 11:
            under.unlock();
            records.push_back(record("unlock", 0, 0, false, under, uploading, delivered));
            break;
        case 12: case 13: {
            if (!uploading.empty()) break;
            const std::size_t tab = 1 + rng.below(2);
            uploading = under.take(tab);
            for (const auto* a : under.real.of(tab)) carried += a->state == AttachmentState::Loading;
            records.push_back(record("send", tab, 0, false, under, uploading, delivered));
            break;
        }
        case 14: {
            if (uploading.empty()) break;
            under.real.uploaded(uploading);
            delivered.insert(delivered.end(), uploading.begin(), uploading.end());
            uploading.clear();
            records.push_back(record("uploadok", 0, 0, false, under, uploading, delivered));
            break;
        }
        default: {
            if (uploading.empty()) break;
            under.real.restore(std::move(uploading));
            uploading.clear();
            ++restored;
            records.push_back(record("uploadfail", 0, 0, false, under, uploading, delivered));
            break;
        }
        }
    }
    std::ofstream out(path);
    if (!out) {
        std::fprintf(stderr, "attachments_walk: cannot write %s\n", path);
        return 1;
    }
    out << "---- MODULE PromptAttachmentsTraceData ----\nEXTENDS Sequences\nTrace == <<\n";
    for (std::size_t i = 0; i < records.size(); ++i) out << "    " << records[i] << (i + 1 < records.size() ? ",\n" : "\n");
    out << ">>\n====\n";
    out.close();
    if (!out) {
        std::fprintf(stderr, "attachments_walk: writing %s failed\n", path);
        return 1;
    }
    // A walk that never carried a loading attachment over a send, never dropped a late load, never cancelled one by
    // the lock or never put a failed upload back checks too little.
    if (fault == Fault::None && (carried == 0 || dropped == 0 || cancelled == 0 || restored == 0 || readyLoads == 0 ||
                                 overBudget == 0)) {
        std::fprintf(stderr, "attachments_walk: seed %llu reached too little (carried %zu, dropped loads %zu, "
            "cancelled %zu, restored %zu, ready loads %zu, over the budget %zu): use more steps\n",
            static_cast<unsigned long long>(seed), carried, dropped, cancelled, restored, readyLoads, overBudget);
        return 1;
    }
    std::printf("attachments_walk: %zu steps; carried %zu, dropped loads %zu, cancelled %zu, restored %zu, ready "
        "loads %zu, over the budget %zu\n", records.size() - 1, carried, dropped, cancelled, restored, readyLoads,
        overBudget);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    Fault fault = Fault::None;
    std::vector<const char*> args;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-sends-loading") == 0) fault = Fault::SendsLoading;
        else if (std::strcmp(argv[i], "--faulty-drops") == 0) fault = Fault::Drops;
        else if (std::strcmp(argv[i], "--faulty-locked") == 0) fault = Fault::Locked;
        else args.push_back(argv[i]);
    }
    if (args.size() != 3) {
        std::fprintf(stderr, "usage: attachments_walk <seed> <steps> [--faulty-sends-loading | --faulty-drops | "
            "--faulty-locked] <out.tla>\n");
        return 2;
    }
    char* end = nullptr;
    const auto seed = std::strtoull(args[0], &end, 10);
    if (*end != 0) {
        std::fprintf(stderr, "attachments_walk: the seed must be a number: %s\n", args[0]);
        return 2;
    }
    const auto steps = std::strtoull(args[1], &end, 10);
    if (*end != 0 || steps == 0) {
        std::fprintf(stderr, "attachments_walk: the steps must be a positive number: %s\n", args[1]);
        return 2;
    }
    return walk(seed, steps, fault, args[2]);
}
