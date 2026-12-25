// A seeded walk over the real KeptKey (kept_key.h), for app/engine/models/EngineWindowKeptKeyTrace.tla: its state and its
// answer after every step.
//
//   app_engine_window_kept_key_walk <seed> <steps> <out.tla> [--faulty-<name>]
#include "app/engine/kept_key.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>

using nexus::app::engine::KeptKey;

int main(int argc, char** argv) {
    if (argc < 4) return 2;
    std::mt19937_64 rng(std::strtoull(argv[1], nullptr, 10));
    const int steps = std::atoi(argv[2]);
    const bool faulty = argc > 4 && std::strncmp(argv[4], "--faulty", 8) == 0;
    const auto yes = [](bool b) { return b ? "TRUE" : "FALSE"; };
    struct Key {
        const char* name;
        std::uint32_t sym;
    };
    constexpr Key keys[] = {{"space", ' '}, {"enter", 0xFF0D}, {"letter", 'a'}};
    struct Text {
        const char* name;
        const char* typed;
        bool composing;
    };
    constexpr Text texts[] = {
        {"space", " ", false}, {"letter", "a", false}, {"paste", "pasted words", false}, {"composing", " ", true}};
    KeptKey kept;
    std::ofstream out(argv[3], std::ios::binary | std::ios::trunc);
    out << "---- MODULE EngineWindowKeptKeyTraceData ----\nEXTENDS Integers, Sequences\nTrace == <<\n";
    for (int i = 0; i < steps; ++i) {
        const Key& key = keys[rng() % 3u];
        const Text& text = texts[rng() % 4u];
        const bool repeat = rng() % 2u == 0, button = rng() % 2u == 0;
        const char* op = "down";
        const char* what = key.name;
        bool dropped = false;
        switch (rng() % 8u) {
        case 0:
            op = "up";
            kept.up(key.sym);
            break;
        case 1:
            op = "blur";
            what = "none";
            kept.forget();
            break;
        case 2:
        case 3:
        case 4:
            op = "text";
            what = text.name;
            dropped = kept.text(text.typed, text.composing);
            break;
        default:
            dropped = kept.down(key.sym, repeat);
            // A button takes Space and Enter alone (window_prax/elements/controls.cpp).
            if (!dropped && button && key.sym != 'a') kept.pressed(key.sym);
            break;
        }
        bool held = kept.held();
        if (faulty && i == 0) held = !held;
        out << (i > 0 ? ",\n" : "") << "    [op |-> \"" << op << "\", what |-> \"" << what << "\", repeat |-> " << yes(repeat)
            << ", button |-> " << yes(button) << ", held |-> " << yes(held) << ", types |-> " << yes(kept.types())
            << ", dropped |-> " << yes(dropped) << "]";
    }
    out << "\n>>\n====\n";
    std::printf("app_engine_window_kept_key_walk seed=%s records %d\n", argv[1], steps);
    return 0;
}
