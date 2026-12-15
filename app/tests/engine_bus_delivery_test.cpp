#include "app/engine/engine.h"

#include <cstdio>
#include <filesystem>
#include <string>

namespace {

int g_checks = 0;
int g_failed = 0;

#define CHECK(expr)                                                               \
    do {                                                                          \
        ++g_checks;                                                               \
        if (!(expr)) {                                                            \
            ++g_failed;                                                           \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr);          \
        }                                                                         \
    } while (0)

bool transcript_contains(const nexus::app::drivers::SessionSnapshot& snap, const std::string& needle) {
    for (const auto& item : snap.transcript) {
        if (item.text.find(needle) != std::string::npos) return true;
    }
    return false;
}

std::filesystem::path make_temp_dir(const char* name) {
    auto p = std::filesystem::temp_directory_path() / name;
    std::error_code ec;
    std::filesystem::remove_all(p, ec);
    std::filesystem::create_directories(p, ec);
    return p;
}

void test_live_and_offline_bus_delivery() {
    using namespace nexus::app;
    const auto dir = make_temp_dir("nexus_engine_bus_delivery_test_1");

    bus::ManualClock manual_clock;
    drivers::MockProcessHost mock_host;

    engine::EngineConfig cfg;
    cfg.state_dir = dir.string();
    cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4";
    cfg.repo_root.clear();
    cfg.clock_override = &manual_clock;
    cfg.driver_process_host_override = &mock_host;

    engine::UnifiedServerEngine eng(cfg);
    CHECK(eng.open().ok());

    // The engine links the shipped drivers library, which starts a Mock driver (never walled)
    // only for an admin AI seat (#1334). Bus delivery does not depend on the seat.
    auto register_mock_ai = [&](const char* name) {
        vault::PqIdentity id;
        CHECK(eng.vault().create_seat_identity(name, name, vault::Owner::glenn, id, /*is_admin=*/true, /*is_server=*/false).ok());
    };
    register_mock_ai("beta");
    register_mock_ai("gamma");
    register_mock_ai("delta");

    // Register two AIs (alpha and beta) and open bus sessions for both.
    CHECK(eng.bus().add_ai("alpha").ok);
    CHECK(eng.bus().add_ai("beta").ok);
    std::uint64_t alpha_sid = 0;
    std::uint64_t beta_sid = 0;
    CHECK(eng.bus().open_session("alpha", alpha_sid, "main", "local", true).ok);
    CHECK(eng.bus().open_session("beta", beta_sid, "main", "local", true).ok);

    // Create and start a live DriverSessionManager session for beta.
    drivers::SessionConfig bcfg;
    bcfg.session_id = std::to_string(beta_sid);
    bcfg.ai_name = "beta";
    bcfg.harness = drivers::Harness::Mock;
    bcfg.binary = "/bin/mock";
    bcfg.project_dir = dir.string();
    CHECK(eng.drivers().create_or_update_session(bcfg).is_ok());
    CHECK(eng.drivers().start_driver(bcfg.session_id).is_ok());

    // 1. Online delivery via bus.send RPC: beta's live DriverSessionManager session must receive it.
    const std::string resp = eng.handle_rpc(
        "alpha",
        R"({"op":"bus.send","to":"beta","subject":"hello-beta","body":"live delivery payload"})");
    CHECK(resp.find("\"ok\":true") != std::string::npos);
    eng.pump_sync();

    const auto* bsnap = eng.drivers().session(bcfg.session_id);
    CHECK(bsnap != nullptr);
    if (bsnap != nullptr) {
        CHECK(bsnap->open_turn != 0);
        CHECK(transcript_contains(*bsnap, "live delivery payload"));
    }
    const auto bmsgs = eng.bus().messages_for_session(beta_sid);
    CHECK(bmsgs.size() == 1);
    if (!bmsgs.empty()) {
        CHECK(bmsgs[0].stage == bus::MessageStage::Delivered);
    }

    // Only beta is running. Its reply must reach the transcript through the
    // normal server tick even with no window connected or explicit driver poll.
    if (bsnap != nullptr && bsnap->open_turn != 0) {
        drivers::proto::Text reply;
        reply.turn = bsnap->open_turn;
        reply.delta = "beta completed the delivery";
        drivers::proto::Done done;
        done.turn = reply.turn;
        mock_host.enqueue_stdout_all(drivers::proto::encode_driver_message(reply));
        mock_host.enqueue_stdout_all(drivers::proto::encode_driver_message(done));
        (void)eng.tick_bus();
        const auto* finished = eng.drivers().session(bcfg.session_id);
        CHECK(finished != nullptr && finished->open_turn == 0);
        CHECK(finished != nullptr && transcript_contains(*finished, reply.delta));
        if (finished != nullptr) {
            const auto count = finished->transcript.size();
            eng.pump_sync();
            const auto* again = eng.drivers().session(bcfg.session_id);
            CHECK(again != nullptr && again->open_turn == 0 && again->transcript.size() == count);
        }
    }

    // 2. Offline AI (gamma): no live driver session -> must NOT be falsely marked Delivered.
    CHECK(eng.bus().add_ai("gamma").ok);
    std::uint64_t gamma_sid = 0;
    CHECK(eng.bus().open_session("gamma", gamma_sid, "main", "local", true).ok);

    const std::string off_resp = eng.handle_rpc(
        "alpha",
        R"({"op":"bus.send","to":"gamma","subject":"offline-check","body":"wait for gamma"})");
    CHECK(off_resp.find("\"ok\":true") != std::string::npos);
    eng.pump_sync();

    const auto gmsgs_before = eng.bus().messages_for_session(gamma_sid);
    CHECK(gmsgs_before.size() == 1);
    if (!gmsgs_before.empty()) {
        CHECK(gmsgs_before[0].stage != bus::MessageStage::Delivered);
    }

    // Now bring gamma's driver session online and pump -> queued message delivers!
    drivers::SessionConfig gcfg;
    gcfg.session_id = std::to_string(gamma_sid);
    gcfg.ai_name = "gamma";
    gcfg.harness = drivers::Harness::Mock;
    gcfg.binary = "/bin/mock";
    gcfg.project_dir = dir.string();
    CHECK(eng.drivers().create_or_update_session(gcfg).is_ok());
    CHECK(eng.drivers().start_driver(gcfg.session_id).is_ok());
    eng.pump_sync();

    const auto* gsnap = eng.drivers().session(gcfg.session_id);
    CHECK(gsnap != nullptr);
    if (gsnap != nullptr) {
        CHECK(gsnap->open_turn != 0);
        CHECK(transcript_contains(*gsnap, "wait for gamma"));
    }
    const auto gmsgs_after = eng.bus().messages_for_session(gamma_sid);
    CHECK(gmsgs_after.size() == 1);
    if (!gmsgs_after.empty()) {
        CHECK(gmsgs_after[0].stage == bus::MessageStage::Delivered);
    }

    // 3. Scheduled wake delivery via tick_bus(): fires only after clock reaches due_at_ms.
    CHECK(eng.bus().add_ai("delta").ok);
    std::uint64_t delta_sid = 0;
    CHECK(eng.bus().open_session("delta", delta_sid, "main", "local", true).ok);
    drivers::SessionConfig dcfg;
    dcfg.session_id = std::to_string(delta_sid);
    dcfg.ai_name = "delta";
    dcfg.harness = drivers::Harness::Mock;
    dcfg.binary = "/bin/mock";
    dcfg.project_dir = dir.string();
    CHECK(eng.drivers().create_or_update_session(dcfg).is_ok());
    CHECK(eng.drivers().start_driver(dcfg.session_id).is_ok());

    bus::ScheduleRequest wreq;
    wreq.from_session = alpha_sid;
    wreq.author_ai = "alpha";
    wreq.to = "delta";
    wreq.subject = "wake-check";
    wreq.body = "scheduled wake payload";
    wreq.in = "2m";
    CHECK(eng.bus().schedule(wreq).status.ok);

    // Before due time: delta has not received the wake.
    (void)eng.tick_bus();
    const auto* dsnap_before = eng.drivers().session(dcfg.session_id);
    CHECK(dsnap_before != nullptr && dsnap_before->open_turn == 0);

    // Advance bus clock past 2m and tick_bus() -> wake fires and delivers to delta's driver session!
    manual_clock.advance(130'000ULL);
    CHECK(eng.tick_bus() >= 1);
    const auto* dsnap_after = eng.drivers().session(dcfg.session_id);
    CHECK(dsnap_after != nullptr);
    if (dsnap_after != nullptr) {
        CHECK(dsnap_after->open_turn != 0);
        CHECK(transcript_contains(*dsnap_after, "scheduled wake payload"));
    }

    eng.close();
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

}  // namespace

int main() {
    test_live_and_offline_bus_delivery();
    std::printf("app_engine_bus_delivery_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
