// Trace walk: drives the real nexus::embed::Outbox with a seeded random sequence of calls and writes each call and
// the counters the code then shows as the TLA+ module EmbedOutboxTraceData, checked by models/EmbedOutboxTrace.tla.
//
//   embed_outbox_walk SEED STEPS OUT.tla [--faulty-KIND]
//
// KIND (overfill, lifo, postafterclose, frameback) sets the matching Outbox::Fault: the un-faulted model must reject
// the run (a step it does not allow, or Matches violated), which is the reversed witness bound to the code.
// KIND corrupt leaves the code alone and rewrites one recorded post, halfway, into a frame step the spec cannot take
// (frame -1): the run must go red, which shows a step the spec cannot take is never passed over.
// One thread, no clock: the sequence is the seed's alone.

#include "outbox.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

using nexus::embed::Outbox;

namespace {

constexpr std::uint32_t kCap = 4; // models/EmbedOutboxTrace.cfg Cap
constexpr std::uint32_t kMaxPollCap = 8;

std::string record(const char* op, std::int64_t arg, const Outbox& ob, std::uint64_t polled_seq) {
    std::ostringstream os;
    os << "[op |-> \"" << op << "\", arg |-> " << arg << ", head |-> " << ob.head() << ", tail |-> " << ob.tail()
       << ", lastSeq |-> " << ob.last_seq() << ", frame |-> " << ob.frame()
       << ", closed |-> " << (ob.closed() ? "TRUE" : "FALSE") << ", polledSeq |-> " << polled_seq << "]";
    return os.str();
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "Usage: %s SEED STEPS OUT.tla [--faulty-KIND]\n", argv[0]);
        return 2;
    }
    const unsigned long seed = std::strtoul(argv[1], nullptr, 10);
    const unsigned long steps = std::strtoul(argv[2], nullptr, 10);
    std::string faulty;
    if (argc >= 5 && std::strncmp(argv[4], "--faulty-", 9) == 0) faulty = argv[4] + 9;

    Outbox ob(kCap);
    if (faulty == "overfill") ob.set_fault_for_walk(Outbox::Fault::Overfill);
    else if (faulty == "lifo") ob.set_fault_for_walk(Outbox::Fault::Lifo);
    else if (faulty == "postafterclose") ob.set_fault_for_walk(Outbox::Fault::PostAfterClose);
    else if (faulty == "frameback") ob.set_fault_for_walk(Outbox::Fault::FrameBack);
    else if (faulty == "corrupt") {
    } else if (!faulty.empty()) {
        std::fprintf(stderr, "unknown fault %s\n", faulty.c_str());
        return 2;
    }

    std::mt19937_64 rng(seed);
    std::vector<std::string> trace;
    std::uint64_t polled_seq = 0;
    trace.push_back(record("init", 0, ob, polled_seq));

    // A run closes only near its end (so most of it exercises the open ring), except a postafterclose run, which
    // closes early so its faulty posts land.
    const unsigned long close_at = faulty == "postafterclose" ? steps / 4 : steps - steps / 10;
    for (unsigned long i = 0; i < steps; ++i) {
        const unsigned c = static_cast<unsigned>(rng() % 100);
        // A burst at a fixed point of every run: six posts into the ring of four (two refused as full, or accepted
        // under overfill), then one wide poll that takes a backlog of four (newest first under lifo).
        const unsigned long burst = steps / 3;
        if (i >= burst && i < burst + 7 && i != close_at) {
            if (i < burst + 6) {
                nxe_decision d{};
                const auto res = ob.post(d);
                trace.push_back(record(res == Outbox::Result::Ok ? "post" : "post_refused", 0, ob, polled_seq));
            } else {
                nxe_decision out[kMaxPollCap];
                std::uint32_t n = 0;
                if (ob.poll(out, kMaxPollCap, &n) == Outbox::Result::Ok) {
                    polled_seq = out[n - 1].seq;
                    trace.push_back(record("poll", kMaxPollCap, ob, polled_seq));
                } else {
                    trace.push_back(record("poll_empty", kMaxPollCap, ob, polled_seq));
                }
            }
            continue;
        }
        if (i == close_at) {
            ob.close();
            trace.push_back(record("close", 0, ob, polled_seq));
        } else if (c < 15) {
            // Mostly forward, sometimes the same frame, sometimes back (refused unless the fault is set).
            const std::int64_t cur = ob.frame();
            const unsigned d = static_cast<unsigned>(rng() % 10);
            std::int64_t f = cur + static_cast<std::int64_t>(d);
            if (d == 0 && cur > 0) f = cur - 1;
            if (faulty == "frameback" && cur > 0 && i > steps / 3) f = cur - 1;
            const auto res = ob.note_frame(f);
            trace.push_back(record(res == Outbox::Result::Ok ? "frame" : "frame_refused", f, ob, polled_seq));
        } else if (c < 60) {
            nxe_decision d{};
            d.kind = static_cast<std::uint32_t>(rng() % 7);
            const auto res = ob.post(d);
            trace.push_back(record(res == Outbox::Result::Ok ? "post" : "post_refused", 0, ob, polled_seq));
        } else {
            const std::uint32_t k = 1u + static_cast<std::uint32_t>(rng() % kMaxPollCap);
            nxe_decision out[kMaxPollCap];
            std::uint32_t n = 0;
            const auto res = ob.poll(out, k, &n);
            if (res == Outbox::Result::Ok) {
                polled_seq = out[n - 1].seq;
                trace.push_back(record("poll", k, ob, polled_seq));
            } else {
                trace.push_back(record("poll_empty", k, ob, polled_seq));
            }
        }
    }

    if (faulty == "corrupt") {
        for (std::size_t i = trace.size() / 2; i < trace.size(); ++i) {
            const std::string post = "[op |-> \"post\", arg |-> 0,";
            if (trace[i].rfind(post, 0) == 0) {
                trace[i] = "[op |-> \"frame\", arg |-> -1," + trace[i].substr(post.size());
                break;
            }
        }
    }

    std::ofstream f(argv[3]);
    f << "---- MODULE EmbedOutboxTraceData ----\nEXTENDS Integers, Sequences\nTrace == <<\n";
    for (std::size_t i = 0; i < trace.size(); ++i) f << "  " << trace[i] << (i + 1 < trace.size() ? ",\n" : "\n");
    f << ">>\n====\n";
    f.close();
    std::printf("embed_outbox_walk: seed %lu records %zu%s%s\n", seed, trace.size() - 1,
                faulty.empty() ? "" : " faulty ", faulty.c_str());
    return 0;
}
