// Drives the real decoder of a bus delivery (src/server/bus_frame.h BusFrame) and the real putting in place
// (src/server/bus_attachment.h prepareBusBody) with a seeded random walk, and writes the trace as a TLA+ module
// (BusBodyStagingTraceData.tla) for models/BusBodyStagingTrace.tla, under which TLC checks that the trace is a
// behaviour of models/BusBodyStaging.tla.
//
//   bus_body_walk <seed> <steps> <out.tla> [--faulty-unbounded]
//
// Each message has a body of a length drawn on both sides of kBusInlineBytes and of whole kBusStageBuffer buffers, with
// escaped bytes, and is fed in chunks of random size that end anywhere, inside an escape included; the line's end comes
// alone. A delivery is cut at random before it is acknowledged (the hook's end): the frame is reset and the message
// comes again. An ended one is put in place in a workspace beside the trace (and checked byte for byte), sometimes cut
// and replayed after that, then acknowledged. The staging directory is checked to show no file at every step: a staged
// body is reached only through its descriptor. Files go only beside the trace; no time, no sockets.
//
// --faulty-unbounded walks a frame that holds every body in memory, as the server did until 2026-11-30. TLC must
// reject its traces.

#include "server/bus_attachment.h"
#include "server/bus_frame.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <set>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace nexus::server;

struct Rng {
    std::uint64_t state;
    std::uint64_t next() {
        std::uint64_t z = (state += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    std::uint64_t below(std::uint64_t n) { return next() % n; }
};

std::size_t pickLength(Rng& rng) {
    const std::size_t buffers[] = {0, kBusStageBuffer, 2 * kBusStageBuffer, 3 * kBusStageBuffer};
    switch (rng.below(6)) {
    case 0: return rng.below(kBusInlineBytes + 1);                   // inline
    case 1: return kBusInlineBytes - 1 + rng.below(3);               // either side of inline
    case 2: return buffers[1 + rng.below(3)] - 2 + rng.below(5);     // either side of whole buffers
    default: return kBusInlineBytes + 1 + rng.below(3 * kBusStageBuffer + 9000);
    }
}

std::string decodedBody(Rng& rng, std::size_t n) {
    std::string body(n, 'a');
    for (auto& c : body) {
        const auto pick = rng.below(40);
        c = pick == 0 ? '\t' : pick == 1 ? '\n' : pick == 2 ? '\r' : pick == 3 ? '\\' : static_cast<char>('a' + pick % 26);
    }
    return body;
}

std::string escaped(const std::string& body) {
    std::string out;
    out.reserve(body.size() + body.size() / 8);
    for (char c : body) {
        switch (c) {
        case '\t': out += "\\t"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\\': out += "\\\\"; break;
        default: out += c;
        }
    }
    return out;
}

std::string readFile(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

int fail(const std::string& why) {
    std::fprintf(stderr, "bus_body_walk: %s\n", why.c_str());
    return 1;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: bus_body_walk <seed> <steps> <out.tla> [--faulty-unbounded]\n");
        return 2;
    }
    char* end = nullptr;
    const auto seed = std::strtoull(argv[1], &end, 10);
    if (*end != 0) return 2;
    const auto steps = std::strtoull(argv[2], &end, 10);
    if (*end != 0 || steps == 0) return 2;
    bool faulty = false;
    for (int i = 4; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-unbounded") == 0) faulty = true;
        else return fail(std::string("unknown argument ") + argv[i]);
    }
    const fs::path out = fs::absolute(argv[3]);
    const fs::path staging = out.parent_path() / "bus-body-staging", workspace = out.parent_path() / "bus-body-workspace";
    std::error_code ec;
    fs::remove_all(staging, ec);
    fs::remove_all(workspace, ec);
    fs::create_directories(staging);
    fs::create_directories(workspace);
    fs::permissions(staging, fs::perms::owner_all);
    const int stagingFd = ::open(staging.c_str(), O_DIRECTORY | O_RDONLY | O_CLOEXEC);
    if (stagingFd < 0) return fail("cannot open the staging directory");

    Rng rng{seed};
    BusFrame frame(stagingFd, faulty ? std::numeric_limits<std::size_t>::max() : kBusInlineBytes);
    std::size_t n = pickLength(rng);
    std::string body = decodedBody(rng, n);
    int message = 0;
    std::string line;
    std::size_t offset = 0;
    long long placed = -1;
    bool acked = false;
    std::vector<std::string> records;
    std::set<std::size_t> lengths{n};
    std::size_t staged = 0, inlined = 0, cuts = 0, replays = 0;
    auto encode = [&] {
        line = std::to_string(1000 + message) + "-0\tsender\t-\tsubject " + std::to_string(message) + "\t" + escaped(body);
        offset = 0;
    };
    encode();
    auto record = [&](const char* op, std::uint64_t k) {
        records.push_back(std::string("[op |-> \"") + op + "\", k |-> " + std::to_string(k) + ", n |-> " +
            std::to_string(n) + ", held |-> " + std::to_string(frame.heldBytes()) + ", written |-> " +
            std::to_string(frame.writtenBytes()) + ", spilled |-> " + (frame.spilled() ? "TRUE" : "FALSE") +
            ", ended |-> " + (frame.ended() ? "TRUE" : "FALSE") + ", placed |-> " + std::to_string(placed) +
            ", acked |-> " + (acked ? "TRUE" : "FALSE") + "]");
    };
    record("init", 0);
    while (records.size() <= steps) {
        if (!fs::is_empty(staging)) return fail("a staged body shows in the staging directory");
        if (acked) {
            ++message;
            n = pickLength(rng);
            body = decodedBody(rng, n);
            lengths.insert(n);
            encode();
            frame.reset(stagingFd);
            placed = -1;
            acked = false;
            record("next", 0);
            continue;
        }
        // A cut before the acknowledgement, at any point (more often once put in place, so that replays are walked):
        // the message comes again from its start.
        if (rng.below(frame.ended() && placed >= 0 ? 4 : 25) == 0) {
            frame.reset(stagingFd);
            offset = 0;
            ++cuts;
            replays += placed >= 0;
            record("cut", 0);
            continue;
        }
        if (offset < line.size()) {
            const auto size = rng.below(4) == 0 ? 1 + rng.below(8) : 1 + rng.below(3 * kBusStageBuffer / 4);
            const auto chunk = std::string_view(line).substr(offset, size);
            const auto before = frame.bodyBytes();
            if (frame.feed(chunk) != BusFrame::Fed::Ok) return fail("a chunk was refused: " + frame.problem());
            offset += chunk.size();
            record("feed", frame.bodyBytes() - before);
            continue;
        }
        if (!frame.ended()) {
            if (frame.feed("\n") != BusFrame::Fed::Ok || !frame.ended()) return fail("the line's end was refused");
            const auto& m = frame.message();
            if (m.bodySize() != n || (m.bodyFile ? !m.body.empty() : m.body != body))
                return fail("the ended frame's body is not the message's");
            record("end", 0);
            continue;
        }
        if (placed < 0 || rng.below(2) == 0) {
            BusBody result;
            std::string why;
            if (!prepareBusBody(workspace.string(), "127.0.0.1:6379", "ai", "bus:ai", frame.message(), result, why)) return fail("put in place: " + why);
            if (n <= kBusInlineBytes && !frame.spilled()) {
                if (result.promptBody != body) return fail("an inline body changed");
                placed = static_cast<long long>(result.promptBody.size());
                ++inlined;
            } else {
                if (readFile(workspace / result.promptBody) != body) return fail("a staged body was not put in place whole");
                placed = static_cast<long long>(fs::file_size(workspace / result.promptBody));
                ++staged;
            }
            record("place", 0);
            continue;
        }
        acked = true;
        record("ack", 0);
    }
    ::close(stagingFd);
    std::ofstream file(out);
    file << "---- MODULE BusBodyStagingTraceData ----\nEXTENDS Integers, Sequences\n";
    file << "TraceInline == " << kBusInlineBytes << "\nTraceBuffer == " << kBusStageBuffer << "\nTraceBodies == {";
    bool first = true;
    for (const auto length : lengths) {
        file << (first ? "" : ", ") << length;
        first = false;
    }
    file << "}\nTrace == <<\n";
    for (std::size_t i = 0; i < records.size(); ++i) file << "    " << records[i] << (i + 1 < records.size() ? ",\n" : "\n");
    file << ">>\n====\n";
    file.close();
    if (!file) return fail("writing " + out.string() + " failed");
    fs::remove_all(staging, ec);
    fs::remove_all(workspace, ec);
    // A walk that never staged a body, never kept one inline, never cut and never replayed checks too little.
    if (!faulty && (staged == 0 || inlined == 0 || cuts == 0 || replays == 0))
        return fail("seed " + std::to_string(seed) + " reached too little (staged " + std::to_string(staged) + ", inline " +
                    std::to_string(inlined) + ", cuts " + std::to_string(cuts) + ", replays " + std::to_string(replays) +
                    "): use more steps");
    std::printf("bus_body_walk: %zu steps; %zu messages, staged %zu, inline %zu, cuts %zu, replays %zu\n",
                records.size() - 1, static_cast<std::size_t>(message) + 1, staged, inlined, cuts, replays);
    return 0;
}
