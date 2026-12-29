// Parity proof for Item 5b (Account-Switch Self-Notices & Sign-In Card Account Switch):
// Compares v2 (31fb97672) against v1.0.80 across a real UnifiedServerEngine + MockProcessHost with two synthetic
// accounts (acct-a: alpha@example.test / "Acct A", acct-b: beta@example.test / "Acct B"):
//   1. Manual / picker account switch while idle (session.set_account):
//      - v1.0.80 (src/sync/hub.cpp:6246-6251, src/server/supervisor.cpp:2375-2404, src/server/drivers.cpp:340-346)
//        delivers `[nexus: since you were last here]` containing `- Your account changed from acct-a to acct-b.`,
//        followed by the fresh-session summary containing `nexus: Switched to beta@example.test (Acct B)` and
//        `[nexus: the person's prompt follows.]\n\nSwitched to another account. Please continue`.
//   2. Mid-turn account switch followed by a peer bus message opening the first turn on acct-b:
//      - Exercises BusEngine::dispatch_batch -> build_return_summary (app/bus/bus.cpp:2444, app/bus/presence.cpp:475)
//        and verifies v1.0.80's `- Your account changed from acct-a to acct-b.` and `[nexus: the bus message follows.]`.
//   3. Sign-in card account switch (PrivateActionKind::SignInClaim -> UnifiedServerEngine::switch_session_account):
//      - v1.0.80 (Hub::switchTo -> Hub::set, src/sync/hub.cpp:4811-4822, 3148, 3204) writes
//        `Switched to beta@example.test (Acct B)` into the transcript, wakes the idle AI automatically with
//        `Switched to another account. Please continue`, and includes both `- Your account changed from acct-a to acct-b.`
//        and `nexus: Switched to beta@example.test (Acct B)` in the AI's turn prompt.
//
// Strictly synthetic names, emails, and tokens; in-memory store fs; deterministic manual clock; no sockets or processes.

#include "app/drivers/json.h"
#include "app/engine/engine.h"
#include "app/engine/secret_service.h"
#include "app/outbound/tests/check.h"
#include "app/store/fs.h"
#include "app/sync/session_action.h"
#include "app/sync/sync.h"
#include "app/tests/claude_token_fixture.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace fs = std::filesystem;
namespace drv = nexus::app::drivers;
using namespace nexus::app;

class Host final : public drv::MockProcessHost {
public:
    std::vector<std::string> lines;
    std::vector<std::string> turn_prompts;
    int threads = 0;
    int turns = 0;
    const std::thread::id loop = std::this_thread::get_id();

    Host() {
        set_reply_handler([this](std::string_view line) -> std::vector<std::string> {
            lines.emplace_back(line);
            drv::JsonValue doc;
            if (!drv::parse_json(line, doc).is_ok() || !doc.get_u64("id").has_value()) return {};
            const std::string method = doc.get_str("method").value_or("");
            std::string result = "{}";
            if (method == "account/read") {
                result = R"({"account":{"type":"chatgpt","planType":"plus"}})";
            } else if (method == "thread/start") {
                result = "{\"thread\":{\"id\":\"thread-" + std::to_string(++threads) + "\"}}";
            } else if (method == "thread/resume") {
                const std::string tid = doc.get("params") ? doc.get("params")->get_str("threadId").value_or("") : "";
                result = "{\"thread\":{\"id\":\"" + tid + "\"}}";
            } else if (method == "turn/start") {
                std::string extracted;
                if (const drv::JsonValue* params = doc.get("params")) {
                    if (const drv::JsonValue* input = params->get("input"); input && input->as_array() && !input->as_array()->empty()) {
                        extracted = (*input->as_array())[0].get_str("text").value_or("");
                    }
                }
                turn_prompts.push_back(std::move(extracted));
                result = "{\"turn\":{\"id\":\"t-" + std::to_string(++turns) + "\"}}";
            } else if (method != "initialize") {
                return {};
            }
            return {"{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(*doc.get_u64("id")) + ",\"result\":" + result + "}"};
        });
    }

    drv::Status spawn(const drv::HarnessLaunchSpec& spec, const std::vector<int>& fds,
                      std::unique_ptr<drv::ProcessHandle>& out) override {
        if (std::this_thread::get_id() != loop) return drv::Status::refused("no background usage probe in unit test");
        return MockProcessHost::spawn(spec, fds, out);
    }
};

struct Server {
    fs::path base;
    Host host;
    bus::ManualClock clock;
    store::MemFs disk;
    std::unique_ptr<engine::UnifiedServerEngine> eng;

    explicit Server(const std::string& tag) : base(fs::absolute("parity-item05b-" + tag)) {
        fs::remove_all(base);
        fs::create_directories(base / "nexus-config");
        fs::create_directories(base / "bin");
        for (const char* p : {"codex", "nexus-wall-exec"}) {
            put(std::string("bin/") + p, "#!/bin/sh\nexit 0\n");
            fs::permissions(base / "bin" / p, fs::perms::owner_all);
        }
        const auto at = [&](const char* p) { return "\"" + (base / "bin" / p).generic_string() + "\""; };
        put("nexus-config/driver-launch.json",
            "{\"version\":1,\"binaries\":{\"codex\":" + at("codex") + "}}");
        put("nexus-config/accounts.json",
            R"({"version":3,"owner":"pat","accounts":[)"
            R"({"name":"acct-a","label":"Acct A","email":"alpha@example.test","provider":"codex","billing":"subscription"},)"
            R"({"name":"acct-b","label":"Acct B","email":"beta@example.test","provider":"codex","billing":"subscription"},)"
            R"({"name":"acct-cy","label":"Acct Cy","email":"cy@example.test","provider":"codex","billing":"subscription"}]})");
        put("nexus-config/ais.json",
            R"({"version":2,"ais":[)"
            R"({"name":"bo","accounts":["acct-a","acct-b"],"admin":true},)"
            R"({"name":"cy","accounts":["acct-cy"],"admin":true}]})");
        test::store_claude_fixture_tokens(base / "nexus-config");
        put(login("bo", "acct-a", true), "synthetic-auth-a");
        put(login("bo", "acct-b", false), "synthetic-auth-b");
        put(login("cy", "acct-cy", true), "synthetic-auth-cy");
        clock.set(1'800'000'000'000ULL);
        start();
    }

    ~Server() {
        if (eng) eng->close();
        std::error_code ec;
        fs::remove_all(base, ec);
    }

    static std::string login(const std::string& ai, const std::string& account, bool primary) {
        return (primary ? "harness/codex/" + ai : "harness-accounts/codex/" + ai + "/" + account) + "/.codex/auth.json";
    }

    void put(const std::string& rel, const std::string& text) {
        fs::create_directories((base / rel).parent_path());
        for (fs::path p = (base / rel).parent_path(); p != base; p = p.parent_path()) {
            fs::permissions(p, fs::perms::owner_all);
        }
        std::ofstream(base / rel) << text;
        fs::permissions(base / rel, fs::perms::owner_read | fs::perms::owner_write);
    }

    void start() {
        if (eng) eng->close();
        engine::EngineConfig cfg;
        cfg.state_dir = base.string();
        cfg.driver_process_host_override = &host;
        cfg.clock_override = &clock;
        cfg.store_fs_override = &disk;
        cfg.login_reaches_drivers = true;
        cfg.repo_root = NEXUS_REPO_ROOT;
        cfg.day1_bridge_nova_clis = false;
        cfg.local_roster_window = true;
        cfg.wall_exec_bin = (base / "bin/nexus-wall-exec").string();
        eng = std::make_unique<engine::UnifiedServerEngine>(cfg);
        const auto st = eng->open();
        CHECK_MSG(st.ok(), st.what);
        (void)eng->tick_bus();
        for (const char* account : {"acct-a", "acct-b", "acct-cy"}) {
            eng->secrets()->hub().report_signed_in(account, true);
        }
    }

    std::string tab_of(const std::string& ai) const {
        for (const auto& id : eng->drivers().session_ids()) {
            if (snap(id).config.ai_name == ai) return id;
        }
        return {};
    }

    const drv::SessionSnapshot& snap(const std::string& id) const {
        return *eng->drivers().session(id);
    }

    void run(int ticks = 60) {
        for (int i = 0; i < ticks; ++i) {
            clock.advance(100);
            (void)eng->tick_bus();
        }
    }

    void prompt(const std::string& id, const std::string& words) {
        CHECK(eng->drivers().submit_prompt(id, words, nullptr, false, clock.now_ms()).is_ok());
        run();
        CHECK_MSG(snap(id).open_turn != 0, words + ": turn did not open; " + snap(id).last_error_message);
    }

    void answer_with_reply(const std::string& id, const std::string& reply_words) {
        const std::string thread = snap(id).vendor_session_id;
        const std::string tid = "t-" + std::to_string(host.turns);
        const std::string mid = "m-" + std::to_string(host.turns);
        host.enqueue_stdout_all("{\"jsonrpc\":\"2.0\",\"method\":\"item/completed\",\"params\":{\"threadId\":\"" + thread +
                                "\",\"turnId\":\"" + tid + "\",\"item\":{\"id\":\"" + mid +
                                "\",\"type\":\"agentMessage\",\"text\":\"" + reply_words + "\"}}}");
        host.enqueue_stdout_all("{\"jsonrpc\":\"2.0\",\"method\":\"turn/completed\",\"params\":{\"threadId\":\"" + thread +
                                "\",\"turn\":{\"id\":\"" + tid + "\",\"status\":\"completed\"}}}");
        run();
        CHECK_MSG(snap(id).open_turn == 0, "turn did not complete");
    }

    std::string sign_in_card_choose(const std::string& id, const std::string& account) {
        signin::PrivateAction a;
        a.kind = signin::PrivateActionKind::SignInClaim;
        a.session = std::stoull(id);
        a.account = account;
        return eng->secrets()->hub().act("window", a);
    }
};

void print_comparison(const char* title, const std::string& observed, const std::string& expected) {
    std::printf("\n============================================================\n");
    std::printf("CASE: %s\n", title);
    std::printf("--- OBSERVED v2 ---\n%s\n--- END OBSERVED v2 ---\n", observed.c_str());
    std::printf("--- EXPECTED v1 ---\n%s\n--- END EXPECTED v1 ---\n", expected.c_str());
    std::printf("============================================================\n");
    std::fflush(stdout);
}

// Case 1: Manual `/account` / picker switch while idle (`kCmdSessionSetAccount`).
void test_manual_picker_switch_while_idle() {
    Server s("manual-idle");
    const std::string id = s.tab_of("bo");
    CHECK(s.snap(id).config.account == "acct-a");

    // Turn 1 on acct-a: person prompts and AI replies, establishing a non-fresh conversation (`has_replied == true`).
    s.prompt(id, "hello-one");
    s.answer_with_reply(id, "reply-one");
    CHECK(s.host.turn_prompts.size() == 1);

    sync::MemoryChannelPair link;
    CHECK(s.eng->start_sync_channel(link.server_side()).ok());
    sync::WindowSync window(link.window_side());
    const auto pump = [&] {
        for (int n = 0; n < 8; ++n) {
            s.eng->pump_sync();
            CHECK(window.tick().is_ok());
        }
    };
    pump();

    // Switch bo's session from acct-a to acct-b via window session.set_account.
    CHECK(window.send_command(sync::kCmdSessionSetAccount, sync::encode_session_action_payload({id, "acct-b"})).is_ok());
    pump();
    s.run();

    CHECK(s.snap(id).config.account == "acct-b");
    CHECK_MSG(s.host.turn_prompts.size() == 2, "expected implicit go-on turn after manual switch");
    const std::string observed = s.host.turn_prompts.size() >= 2 ? s.host.turn_prompts.back() : "<no turn opened>";

    const std::string expected_v1 =
        "[nexus: since you were last here]\n"
        "What changed while you were away:\n"
        "- Your account changed from acct-a to acct-b.\n"
        "Nothing is in flight.\n"
        "Your presence: on duty.\n\n"
        "[nexus: this conversation with bo continues in a fresh harness session. Its newest entries so far, oldest first:]\n"
        "The person: hello-one\n"
        "You: reply-one\n"
        "nexus: Switched to beta@example.test (Acct B)\n"
        "[nexus: the person's prompt follows.]\n\n"
        "Switched to another account. Please continue";

    print_comparison("1. Manual /account switch while idle (acct-a -> acct-b)", observed, expected_v1);

    CHECK_MSG(observed.find("[nexus: since you were last here]") != std::string::npos,
              "manual switch turn is missing `[nexus: since you were last here]` return summary");
    CHECK_MSG(observed.find("- Your account changed from acct-a to acct-b.") != std::string::npos,
              "manual switch turn is missing `- Your account changed from acct-a to acct-b.`");
    CHECK_MSG(observed.find("nexus: Switched to beta@example.test (Acct B)") != std::string::npos,
              "manual switch turn is missing `nexus: Switched to beta@example.test (Acct B)`");
    CHECK_MSG(observed.find("[nexus: the person's prompt follows.]\n\nSwitched to another account. Please continue") !=
                  std::string::npos,
              "manual switch turn is missing v1's `[nexus: the person's prompt follows.]` trailer before go_on");
}

// Case 2: Account switch during Turn 1 followed by a peer bus message opening Turn 2 on acct-b
// (exercises BusEngine::dispatch_batch -> build_return_summary directly).
void test_bus_opener_after_account_switch() {
    Server s("bus-after-switch");
    const std::string bo_id = s.tab_of("bo");
    const std::string cy_id = s.tab_of("cy");
    CHECK(!bo_id.empty() && !cy_id.empty());

    sync::MemoryChannelPair link;
    CHECK(s.eng->start_sync_channel(link.server_side()).ok());
    sync::WindowSync window(link.window_side());
    const auto pump = [&] {
        for (int n = 0; n < 8; ++n) {
            s.eng->pump_sync();
            CHECK(window.tick().is_ok());
        }
    };
    pump();

    // Open Turn 1 on acct-a, choose acct-b while Turn 1 is open (so no idle go_on fires), then finish Turn 1.
    s.prompt(bo_id, "hello-one");
    CHECK(window.send_command(sync::kCmdSessionSetAccount, sync::encode_session_action_payload({bo_id, "acct-b"})).is_ok());
    pump();
    s.answer_with_reply(bo_id, "reply-one");
    CHECK(s.snap(bo_id).config.account == "acct-b");
    CHECK(s.snap(bo_id).open_turn == 0);
    CHECK(s.host.turn_prompts.size() == 1);

    // Peer AI `cy` sends a bus message that opens Turn 2 on `acct-b` via BusEngine::dispatch_batch.
    const auto receipt = s.eng->bus().send(bus::SendRequest{std::stoull(cy_id), "cy", "bo", "ping", "peer-hello", {}, {}});
    CHECK_MSG(receipt.status.ok, receipt.status.message);
    s.run();

    CHECK_MSG(s.host.turn_prompts.size() == 2, "expected peer bus message to open turn 2 on acct-b");
    const std::string observed = s.host.turn_prompts.size() >= 2 ? s.host.turn_prompts.back() : "<no turn opened>";

    const std::string expected_v1_snippets =
        "[nexus: since you were last here]\n"
        "What changed while you were away:\n"
        "- Your account changed from acct-a to acct-b.\n"
        "...\n"
        "[nexus: this conversation with bo continues in a fresh harness session. Its newest entries so far, oldest first:]\n"
        "The person: hello-one\n"
        "You: reply-one\n"
        "nexus: Switched to beta@example.test (Acct B)\n"
        "[nexus: the bus message follows.]\n\n"
        "<bus envelope from cy>";

    print_comparison("2. Peer bus message opening first turn after switch (acct-a -> acct-b)", observed, expected_v1_snippets);

    CHECK_MSG(observed.find("- Your account changed from acct-a to acct-b.") != std::string::npos,
              "bus-opened turn after switch is missing `- Your account changed from acct-a to acct-b.`");
    CHECK_MSG(observed.find("[nexus: the bus message follows.]\n\n") != std::string::npos,
              "bus-opened turn after switch used `[nexus: the prompt follows.]` instead of `[nexus: the bus message follows.]`");
}

// Case 3: Sign-in card account switch (`PrivateActionKind::SignInClaim` -> `UnifiedServerEngine::switch_session_account`).
void test_sign_in_card_account_switch() {
    Server s("signin-card");
    const std::string id = s.tab_of("bo");
    CHECK(s.snap(id).config.account == "acct-a");

    // Turn 1 on acct-a completes with an AI reply.
    s.prompt(id, "hello-one");
    s.answer_with_reply(id, "reply-one");
    CHECK(s.host.turn_prompts.size() == 1);

    // Person selects acct-b on the sign-in card.
    const std::string claim_err = s.sign_in_card_choose(id, "acct-b");
    CHECK_MSG(claim_err.empty(), claim_err);
    s.run();

    CHECK(s.snap(id).config.account == "acct-b");

    const bool transcript_has_switch_notice = std::any_of(
        s.snap(id).transcript.begin(), s.snap(id).transcript.end(), [](const drv::SessionSnapshot::TranscriptItem& item) {
            return item.kind == drv::SessionSnapshot::TranscriptItem::Kind::Notice &&
                   item.text == "Switched to beta@example.test (Acct B)";
        });
    const bool auto_woke_go_on = s.host.turn_prompts.size() >= 2;

    std::printf("\n============================================================\n");
    std::printf("CASE: 3a. Sign-in card switch immediate effects (acct-a -> acct-b)\n");
    std::printf("OBSERVED v2: transcript_has_switch_notice=%s, auto_woke_go_on=%s (turn_prompts=%zu, open_turn=%llu)\n",
                transcript_has_switch_notice ? "true" : "false", auto_woke_go_on ? "true" : "false",
                s.host.turn_prompts.size(), static_cast<unsigned long long>(s.snap(id).open_turn));
    std::printf("EXPECTED v1: transcript_has_switch_notice=true (`Switched to beta@example.test (Acct B)`), "
                "auto_woke_go_on=true (`Switched to another account. Please continue`)\n");
    std::printf("============================================================\n");
    std::fflush(stdout);

    CHECK_MSG(transcript_has_switch_notice,
              "sign-in card switch omitted `Switched to beta@example.test (Acct B)` transcript notice");
    CHECK_MSG(auto_woke_go_on,
              "sign-in card switch omitted `Switched to another account. Please continue` go-on turn");

    // If v2 did not auto-wake, send a follow-up prompt so we also inspect what prompt text acct-b receives.
    if (!auto_woke_go_on) {
        s.prompt(id, "after-card-switch");
    }
    const std::string observed = s.host.turn_prompts.size() >= 2 ? s.host.turn_prompts.back() : "<no turn opened>";

    const std::string expected_v1 =
        "[nexus: since you were last here]\n"
        "What changed while you were away:\n"
        "- Your account changed from acct-a to acct-b.\n"
        "Nothing is in flight.\n"
        "Your presence: on duty.\n\n"
        "[nexus: this conversation with bo continues in a fresh harness session. Its newest entries so far, oldest first:]\n"
        "The person: hello-one\n"
        "You: reply-one\n"
        "nexus: Switched to beta@example.test (Acct B)\n"
        "[nexus: the person's prompt follows.]\n\n"
        "Switched to another account. Please continue";

    print_comparison("3b. First turn prompt on acct-b after sign-in card switch", observed, expected_v1);

    CHECK_MSG(observed.find("- Your account changed from acct-a to acct-b.") != std::string::npos,
              "sign-in card switch turn is missing `- Your account changed from acct-a to acct-b.`");
    CHECK_MSG(observed.find("nexus: Switched to beta@example.test (Acct B)") != std::string::npos,
              "sign-in card switch turn is missing `nexus: Switched to beta@example.test (Acct B)` in fresh-session summary");
}

}  // namespace

int main() {
    test_manual_picker_switch_while_idle();
    test_bus_opener_after_account_switch();
    test_sign_in_card_account_switch();
    return check::finish("parity_item05b_account_switch_notice_test");
}
