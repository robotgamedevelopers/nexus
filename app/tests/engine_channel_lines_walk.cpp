// Deterministic trace walk binding app/engine/models/EngineChannelLines.tla to nexus::app::engine::ChannelLines: a
// ChannelLines(3) is fed seeded reads of 'a' and '\n' on one channel. As the loop does (run_ssp_server_loop), a feed
// that says too_long closes the channel, nothing more is fed to it, and the sweep erases it; a channel may also go
// with a line half read. After every step the walk records what the object holds of the channel, whether it is
// closed, and every line delivered on it. TLC checks the trace against the model (EngineChannelLinesTrace). No time,
// no sockets, no files but the trace it writes.
//
// --faulty-count records one byte more than the reader holds at one step: Matches must be violated.
#include "app/engine/channel_lines.h"
#include "walk.h"

#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace engine = nexus::app::engine;

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;

    constexpr std::uint64_t kChannel = 5;
    engine::ChannelLines lines(3);
    bool closed = false;
    std::vector<std::size_t> delivered;
    std::vector<std::string> records;
    bool faulted = false;
    std::size_t closes = 0;

    auto record = [&](const char* op, const std::string& chunk_tla) {
        std::size_t buffered = lines.buffered_bytes(kChannel);
        if (args.faulty == "count" && !faulted && records.size() > 6 && buffered > 0) {
            ++buffered;
            faulted = true;
        }
        std::string out = "<<";
        for (std::size_t i = 0; i < delivered.size(); ++i) out += (i ? ", " : "") + std::to_string(delivered[i]);
        out += ">>";
        records.push_back(std::string("[op |-> \"") + op + "\", chunk |-> " + chunk_tla + ", buffered |-> " +
                          std::to_string(buffered) + ", closed |-> " + walk::boolean(closed) + ", out |-> " + out +
                          "]");
    };
    auto feed = [&](const std::string& chunk) {
        std::string tla = "<<";
        for (std::size_t i = 0; i < chunk.size(); ++i) {
            tla += std::string(i ? ", " : "") + (chunk[i] == '\n' ? "\"nl\"" : "\"x\"");
        }
        tla += ">>";
        if (lines.feed(kChannel, chunk, [&](std::string_view line) { delivered.push_back(line.size()); }) ==
            engine::ChannelLines::Feed::too_long) {
            closed = true;
            ++closes;
        }
        record("feed", tla);
    };
    auto erase = [&] {
        lines.erase(kChannel);
        closed = false;
        delivered.clear();
        record("erase", "<<>>");
    };

    record("init", "<<>>");
    // The boundary first: one under, at (in two reads), one over with its newline, one over with none.
    feed("aa\n");
    feed("a");
    feed("aa\n\n");
    feed("aaaa\naa\n");
    erase();
    feed("aaa");
    feed("a");
    erase();
    feed("a\naa");
    erase();

    walk::Random rnd(args.seed);
    while (static_cast<int>(records.size()) - 1 < args.steps) {
        if (closed || (lines.buffered_bytes(kChannel) > 0 && rnd.below(12) == 0)) {
            erase();
            continue;
        }
        const unsigned len = rnd.below(7);
        std::string chunk;
        for (unsigned i = 0; i < len; ++i) chunk.push_back(rnd.below(3) == 0 ? '\n' : 'a');
        feed(chunk);
    }
    if (closes < 2) {
        std::fprintf(stderr, "walk: only %zu closes in the trace\n", closes);
        return 1;
    }
    return walk::write(args.out, "EngineChannelLinesTraceData", records, "") ? 0 : 1;
}
