// Drives the real TranscriptItems (app/window/transcript_items.h) with a seeded random walk and writes the trace as a TLA+
// module (AppTranscriptItemsTraceData.tla), under which TLC checks (app/window/models/AppTranscriptItemsTrace.tla) that it
// is a behaviour of AppTranscriptItems.tla.
//
//   transcript_items_walk <seed> <steps> <out.tla> [--faulty-switch]
//
// Each step is one of: an entry of some kind arrives and is grouped; a frame looks, at the end or at some offset, one
// frame on from the last or several, after the last frame's items were given heights; an entry comes between the others or
// before them all, and they are grouped again; the same entries looked at in the other mode, and what was cut there cut here;
// /clear. Odd seeds walk with hide mode
// on. The walk is a pure function of its arguments (splitmix64), with no clock.
//
// --faulty-switch does not mark the switches it adds as switches, so the code stacks them, and TLC must reject the trace.
#include "../transcript_items.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace nexus::app::window;

struct Rng {
    std::uint64_t s;
    std::uint64_t next() {
        std::uint64_t z = (s += 0x9e3779b97f4a7c15ull);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
        return z ^ (z >> 31);
    }
    int below(int n) { return static_cast<int>(next() % static_cast<std::uint64_t>(n)); }
};

constexpr std::uint64_t kApart = 1u << 20;   // between entry numbers: room for the ten that may come between
constexpr const char* kKinds[] = {"ai", "aic", "long", "tool", "bus", "switch"};

Entry made(const std::string& kind, bool faulty) {
    Entry e;
    e.text = "x";
    if (kind == "ai" || kind == "aic" || kind == "long") {
        e.kind = EntryKind::Ai;
        e.continues = kind == "aic";
        if (kind == "long") e.text.assign(kPieceEntryBytes + 1, 'x');
    } else if (kind == "tool") {
        e.kind = EntryKind::Tool;
    } else if (kind == "bus") {
        e.kind = EntryKind::Bus;
    } else {
        e.kind = EntryKind::CommandNotice;
        e.text = "Switched to a@example.test";
        e.account_email_end = faulty ? 0u : static_cast<std::uint32_t>(e.text.size());
    }
    return e;
}

std::string places(const std::vector<std::uint32_t>& list) {
    std::string out = "{";
    for (const auto p : list) out += (out.size() > 1 ? ", " : "") + std::to_string(p);
    return out + "}";
}

const char* gap_name(ItemGap gap) {
    switch (gap) {
        case ItemGap::Entry: return "entry";
        case ItemGap::Reply: return "reply";
        case ItemGap::Paragraph: return "paragraph";
        case ItemGap::ListItem: return "list";
        case ItemGap::Flush: return "flush";
    }
    return "";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4 || (argc > 4 && std::string(argv[4]) != "--faulty-switch")) {
        std::fprintf(stderr, "usage: transcript_items_walk <seed> <steps> <out.tla> [--faulty-switch]\n");
        return 2;
    }
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const int steps = std::atoi(argv[2]);
    const bool faulty = argc > 4, hide = seed % 2 == 1;
    Rng rng{seed};

    EntryRules rules;
    rules.hides_tools = rules.hides_bus = true;
    ItemSizes sizes;
    sizes.entry_gap = 40;
    sizes.line_pitch = 30;
    sizes.body_size = 20;
    sizes.tool_pitch = 20;
    std::vector<Entry> entries;
    TranscriptItems items;
    std::uint64_t frame = 1;
    std::string trace;
    const auto record = [&](const std::string& step) {
        std::string out = "[" + step + ", items |-> <<";
        for (std::size_t i = 0; i < items.size(); ++i) {
            const Item& item = items[i];
            out += std::string(i != 0 ? ", " : "") + "[first |-> " + std::to_string(item.first) + ", count |-> " +
                   std::to_string(item.count) + ", piece |-> " + std::to_string(item.piece.index) + ", pieces |-> " +
                   std::to_string(item.piece.count) + ", gap |-> \"" + gap_name(item.gap) + "\"]";
        }
        trace += (trace.empty() ? "" : ",\n") + out + ">>, held |-> " + places(items.held()) + ", declared |-> " +
                 places(items.declared()) + "]";
    };
    for (int step = 0; step < steps; ++step) {
        const int what = rng.below(14);
        if (!entries.empty() && (entries.size() >= 10 || rng.below(40) == 0)) {
            entries.clear();
            items = TranscriptItems{};
            record("op |-> \"clear\"");
        } else if (what < 5 || items.empty()) {
            const std::string kind = kKinds[rng.below(6)];
            entries.push_back(made(kind, faulty));
            entries.back().entry_seq = entries.size() == 1 ? kApart : entries[entries.size() - 2].entry_seq + kApart;
            items.group(ItemSource{entries, entries.size(), rules, sizes, hide, false, false, true}, nullptr);
            record("op |-> \"arrive\", kind |-> \"" + kind + "\"");
        } else {
            std::vector<std::pair<std::size_t, float>> heights;
            for (const auto at : items.declared()) heights.emplace_back(at, static_cast<float>(20 + 10 * rng.below(12)));
            items.laid_out(400, heights, sizes);
            if (what >= 12) {
                const ItemSource there{entries, entries.size(), rules, sizes, !hide, false, false, true};
                TranscriptItems other;
                other.assume_width(400);
                other.group(there, nullptr);
                (void)other.in_sight(there, false, static_cast<float>(rng.below(1500)), 200, 0, 0, [](std::size_t) {
                    std::vector<PieceSpan> spans(2);
                    spans[1].gap = ItemGap::Paragraph;
                    for (auto& span : spans) span.chars = 1000;
                    return spans;
                });
                items.group(ItemSource{entries, entries.size(), rules, sizes, hide, false, false, true}, &other);
                std::vector<std::uint32_t> cut_there;
                for (const auto& item : other.all()) {
                    if (item.piece.count > 1) cut_there.push_back(item.first);
                }
                record("op |-> \"mirror\", measured |-> " + places(cut_there));
                continue;
            }
            if (what >= 10) {
                std::vector<std::uint64_t> seqs;
                for (const auto& e : entries) seqs.push_back(e.entry_seq);
                std::vector<std::uint32_t> measured;   // the cut replies with a piece laid out
                for (const auto& item : items.all()) {
                    if (item.piece.count > 1 && item.height > 0) measured.push_back(item.first);
                }
                items.clear_for(seqs, sizes);
                const std::string kind = kKinds[rng.below(6)];
                const auto at = static_cast<std::size_t>(rng.below(static_cast<int>(entries.size()) + 1));
                Entry between = made(kind, faulty);
                const std::uint64_t before = at == 0 ? 0 : entries[at - 1].entry_seq;
                between.entry_seq = at == entries.size() ? before + kApart : before + (entries[at].entry_seq - before) / 2;
                entries.insert(entries.begin() + static_cast<std::ptrdiff_t>(at), std::move(between));
                items.group(ItemSource{entries, entries.size(), rules, sizes, hide, false, false, true}, nullptr);
                for (auto& first : measured) first += first >= at ? 1u : 0u;
                record("op |-> \"regroup\", kind |-> \"" + kind + "\", at |-> " + std::to_string(at) + ", measured |-> " +
                       places(measured));
                continue;
            }
            const bool next = rng.below(4) != 0;
            frame += next ? 1 : 5;
            const bool at_end = rng.below(2) == 0;
            const auto offset = static_cast<float>(rng.below(1500));
            const auto viewport = static_cast<float>(60 + 60 * rng.below(5));
            const auto two = [](std::size_t) {
                std::vector<PieceSpan> spans(2);
                spans[1].gap = ItemGap::Paragraph;
                for (auto& span : spans) span.chars = 1000;
                return spans;
            };
            const auto sight = items.in_sight(ItemSource{entries, entries.size(), rules, sizes, hide, false, false, true},
                                              at_end, offset, viewport, 0, frame, two);
            record("op |-> \"look\", first |-> " + std::to_string(sight.first) + ", end |-> " + std::to_string(sight.end) +
                   ", next |-> " + (next ? "TRUE" : "FALSE"));
        }
    }
    std::ofstream file(argv[3]);
    if (!file) {
        std::fprintf(stderr, "transcript_items_walk: cannot write %s\n", argv[3]);
        return 1;
    }
    file << "---- MODULE AppTranscriptItemsTraceData ----\nEXTENDS Integers, Sequences\nTraceHide == "
         << (hide ? "TRUE" : "FALSE") << "\nTrace == <<\n" << trace << "\n>>\n====\n";
    std::printf("transcript_items_walk: seed %llu, records %d%s\n", static_cast<unsigned long long>(seed), steps,
                faulty ? ", faulty" : "");
    return 0;
}
