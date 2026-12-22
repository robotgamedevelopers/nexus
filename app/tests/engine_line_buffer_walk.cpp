// Deterministic trace walk binding app/engine/models/EngineLineBuffer.tla to nexus::app::engine::LineBuffer: a
// LineBuffer(3, 2) is fed seeded chunks of 'a' and '\n' (and reset now and then), and after every step the walk
// records what the object holds and every line or head it has given. TLC checks the trace against the model
// (EngineLineBufferTrace). No time, no sockets, no files but the trace it writes.
//
// --faulty-count records one byte more than the buffer holds at one step: Matches must be violated.
#include "app/engine/line_buffer.h"
#include "walk.h"

#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace engine = nexus::app::engine;

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;

    engine::LineBuffer lb(3, 2);
    std::vector<std::string> given;  // the model's `out`, as TLA+ records
    std::vector<std::string> records;
    bool faulted = false;

    auto record = [&](const char* op, const std::string& chunk_tla) {
        std::size_t buffered = lb.buffered();
        if (args.faulty == "count" && !faulted && records.size() > 8 && buffered > 0) {
            ++buffered;
            faulted = true;
        }
        std::string out = "<<";
        for (std::size_t i = 0; i < given.size(); ++i) out += (i ? ", " : "") + given[i];
        out += ">>";
        records.push_back(std::string("[op |-> \"") + op + "\", chunk |-> " + chunk_tla +
                          ", buffered |-> " + std::to_string(buffered) + ", dropping |-> " +
                          walk::boolean(lb.dropping()) + ", out |-> " + out + "]");
    };
    auto feed = [&](const std::string& chunk) {
        std::string tla = "<<";
        for (std::size_t i = 0; i < chunk.size(); ++i) tla += std::string(i ? ", " : "") + (chunk[i] == '\n' ? "\"nl\"" : "\"x\"");
        tla += ">>";
        lb.feed(
            chunk,
            [&](std::string_view line) { given.push_back("[kind |-> \"line\", len |-> " + std::to_string(line.size()) + "]"); },
            [&](std::string_view head) {
                given.push_back("[kind |-> \"overlong\", len |-> " + std::to_string(head.size()) + "]");
            });
        record("feed", tla);
    };

    record("init", "<<>>");
    // The boundary first, then seeded chunks: one under, at, one over, far over, and a line across chunks.
    feed("aa\n");
    feed("aaa\n");
    feed("aaaa\n");
    feed("aaaaaaaaa");
    feed("aa\naa");
    feed("a\n\n");
    feed("aaa");
    lb.reset();
    record("reset", "<<>>");
    feed("a\n");

    walk::Random rnd(args.seed);
    while (static_cast<int>(records.size()) - 1 < args.steps) {
        if (rnd.below(10) == 0 && (lb.buffered() > 0 || lb.dropping())) {
            lb.reset();
            record("reset", "<<>>");
            continue;
        }
        const unsigned len = rnd.below(7);
        std::string chunk;
        for (unsigned i = 0; i < len; ++i) chunk.push_back(rnd.below(4) == 0 ? '\n' : 'a');
        feed(chunk);
    }
    return walk::write(args.out, "EngineLineBufferTraceData", records, "") ? 0 : 1;
}
