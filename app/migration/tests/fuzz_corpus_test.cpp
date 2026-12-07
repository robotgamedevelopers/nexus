#include "../fuzz/fuzz_v1_migration.h"

#include <cstdint>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

int main() {
    using namespace nexus::app::migration;

    // 1. Deterministic structured corpus covering all 8 selector arms
    std::vector<std::vector<std::uint8_t>> corpus;
    auto add_seed = [&](std::uint8_t sel, std::string_view payload) {
        std::vector<std::uint8_t> b;
        b.reserve(1 + payload.size());
        b.push_back(sel);
        b.insert(b.end(),
                 reinterpret_cast<const std::uint8_t*>(payload.data()),
                 reinterpret_cast<const std::uint8_t*>(payload.data()) + payload.size());
        corpus.push_back(std::move(b));
    };

    V1StoreState st;
    st.next_session = 2;
    V1Session s1;
    s1.id = 1;
    s1.info.ai_name = "emma";
    s1.info.harness = "antigravity";
    s1.info.account = "work";
    s1.info.model = "gemini";
    s1.info.effort = "high";
    s1.info.closed = true;
    s1.info.archived = true;
    s1.info.archived_ms = 1796000000000ull;
    s1.transcript.push_back(V1Entry{0, "hello", true, 0, 0, {}, false, false, false, false});
    s1.driver.ended_work = {"job-1 exited 0"};
    s1.driver.driver_live = true;
    st.sessions[1] = s1;
    const auto snap = encode_v1_snapshot_file(1, encode_v1_snapshot_payload(st));
    const auto rec = encode_v1_log_record(2, encode_v1_record_payload(0, {}, "win-1", 1));
    std::string store_combined(reinterpret_cast<const char*>(snap.data()), snap.size());
    store_combined.append(reinterpret_cast<const char*>(rec.data()), rec.size());
    add_seed(0, store_combined);

    V1NotesState notes;
    notes.next_id = 3;
    notes.epoch = "0123456789abcdef";
    notes.wakes.push_back({"nw-1", "emma", "emma", 1000, 301000, "tick", "body", "hb", 1, 300000, 301000});
    notes.board.push_back({"nb-2", "emma", "", 1000, "shared note", "", 0, {}});
    add_seed(1, encode_v1_notes(notes));

    add_seed(2, R"({"version":3,"accounts":[{"name":"work","provider":"claude","billing":"subscription"}]})");
    add_seed(3, R"({"version":2,"ais":[{"name":"emma","accounts":["work"],"default":"work","limit":true}]})");
    add_seed(4, R"({"transcript_style":{"scanner_motion":"linear"}})");
    add_seed(5, R"({"meta":{},"streams":[{"id":"s1","repo":"r/n"}],"cards":[{"id":"c1","stream_id":"s1","state":"landed","head_sha":"0123456789abcdef0123456789abcdef01234567"}]})");
    add_seed(6, "machine studio\ndashboard https://sprint.local Sprint\n");
    add_seed(7, encode_v1_composers({{"localhost", "emma", "held msg", "draft msg"}}));

    // 2. Mutated + truncated + bit-flipped adversarial corpus (2,000 inputs)
    std::mt19937_64 rng(0xC0FFEE20261207ULL);
    const std::size_t base_n = corpus.size();
    for (std::size_t i = 0; i < 2000; ++i) {
        auto mutated = corpus[i % base_n];
        const unsigned op = static_cast<unsigned>(rng() % 4);
        if (op == 0 && mutated.size() > 2) {
            mutated.resize(1 + (rng() % (mutated.size() - 1)));
        } else if (op == 1 && !mutated.empty()) {
            const std::size_t idx = rng() % mutated.size();
            mutated[idx] ^= static_cast<std::uint8_t>(1u << (rng() % 8));
        } else if (op == 2) {
            const std::size_t extra = 1 + (rng() % 64);
            for (std::size_t k = 0; k < extra; ++k) mutated.push_back(static_cast<std::uint8_t>(rng() & 0xFFu));
        } else if (mutated.size() > 4) {
            const std::size_t idx = 1 + (rng() % (mutated.size() - 1));
            mutated[idx] = 0;
        }
        fuzz::fuzz_one_input(mutated.data(), mutated.size());
    }
    for (const auto& c : corpus) {
        fuzz::fuzz_one_input(c.data(), c.size());
    }
    std::printf("app_migration_fuzz_corpus_test: 2008 structured + mutated inputs clean\n");
    return 0;
}
