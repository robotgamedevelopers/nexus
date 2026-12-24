// Seeded walk over the real FramePieces and a link whose queue takes two pieces, written as a TLA+ trace module for
// app/sync/models/AppFramePiecesTrace.tla.
//
//   app_frame_pieces_walk SEED STEPS OUT.tla [--faulty-rest]
//
// --faulty-rest records nothing as kept while a frame's end is: the trace check must refuse it.
#include "frame_pieces.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>

namespace sync_ns = nexus::app::sync;

namespace {

constexpr std::size_t kPiece = sync_ns::FramePieces::kPieceBytes;
constexpr int kQueue = 2;

int size_of(int frame) { return frame % 3 == 1 ? 1 : frame % 3 == 2 ? 3 : 2; }  // the model's Size

// Each piece begins with its frame and its number; the last is ten bytes short of a piece.
std::vector<std::uint8_t> frame_of(int frame) {
    std::vector<std::uint8_t> out(static_cast<std::size_t>(size_of(frame)) * kPiece - 10);
    for (int p = 0; p < size_of(frame); ++p) {
        const int tag[2] = {frame, p + 1};
        std::memcpy(out.data() + static_cast<std::size_t>(p) * kPiece, tag, sizeof tag);
    }
    return out;
}

int run(std::uint32_t seed, int steps, const char* path, bool faulty_rest) {
    std::mt19937 rng(seed);
    sync_ns::FramePieces pieces;
    int next = 1, room = kQueue, sent = 0;  // sent: the frame accepted last
    std::string out;
    bool kept_ever = false;
    const auto write = [&](const std::uint8_t* bytes, std::size_t n) {
        if (room == 0) return false;
        --room;
        int tag[2];
        if (n < sizeof tag) return false;
        std::memcpy(tag, bytes, sizeof tag);
        out += (out.empty() ? "<<" : ", <<") + std::to_string(tag[0]) + ", " + std::to_string(tag[1]) + ">>";
        return true;
    };
    std::vector<std::string> records;
    const auto record = [&](const char* op, int n) {
        std::string rest;
        if (const std::size_t kept = pieces.kept("c"); kept != 0) {
            kept_ever = true;
            const int left = static_cast<int>((kept + kPiece - 1) / kPiece);
            if (!faulty_rest) rest = std::to_string(sent) + ", " + std::to_string(size_of(sent) - left + 1);
        }
        records.push_back(std::string("[op |-> \"") + op + "\", n |-> " + std::to_string(n) + ", next |-> " +
                          std::to_string(next) + ", room |-> " + std::to_string(room) + ", out |-> <<" + out +
                          ">>, rest |-> <<" + rest + ">>]");
    };
    record("start", 0);
    for (int i = 0; i < steps; ++i) {
        const unsigned op = i < 2 ? 0u : static_cast<unsigned>(rng() % 20);  // the second frame is past the queue
        if (op < 8) {
            const auto frame = frame_of(next);
            if (pieces.send("c", frame.data(), frame.size(), write).is_ok()) sent = next++;
            record("send", 0);
        } else if (op < 11) {
            (void)pieces.flush("c", write);
            record("flush", 0);
        } else if (op < 19) {
            const int n = 1 + static_cast<int>(rng() % 2);
            room = std::min(kQueue, room + n);
            record("drain", n);
        } else {
            pieces.clear();
            out.clear();
            room = kQueue;
            record("newlink", 0);
        }
    }
    if (!kept_ever) return 3;
    std::FILE* f = std::fopen(path, "wb");
    if (!f) return 1;
    std::fprintf(f, "---- MODULE AppFramePiecesTraceData ----\nEXTENDS Sequences, Integers\nTrace == <<\n");
    for (std::size_t i = 0; i < records.size(); ++i)
        std::fprintf(f, "  %s%s\n", records[i].c_str(), i + 1 < records.size() ? "," : "");
    std::fprintf(f, ">>\n====\n");
    if (std::fclose(f) != 0) return 1;
    std::printf("records %zu\n", records.size() - 1);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    const bool faulty = argc == 5 && std::strcmp(argv[4], "--faulty-rest") == 0;
    if (argc != 4 && !faulty) return 2;
    return run(static_cast<std::uint32_t>(std::strtoul(argv[1], nullptr, 10)), std::atoi(argv[2]), argv[3], faulty);
}
