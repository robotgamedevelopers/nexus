// The AIs of a running server hear of each other, as v1.0.80 told them (src/sync/hub.cpp serveFriendNotes, deliverBus,
// wakeFriends; land/parity-lines rows 1773, 2800-2813 of hub.cpp). The whole UnifiedServerEngine over scripted drivers and
// a manual clock: a friend whose driver fails, that runs out of credits, comes back, is new, or never took a message
// is in what the engine writes to the other AI's driver at its next turn, once, and never in the conversation.
//
// Before this the engine never read its drivers for the bus: every one of these was silent.
#include "friends_rig.h"

#include "app/broker/mcp_server.h"
#include "app/engine/engine.h"

#include <filesystem>
#include <functional>

namespace {

using namespace nexus::app;
namespace fs = std::filesystem;

int g_checks = 0;
int g_failed = 0;

void check(bool ok, const std::string& what, const std::string& got = {}) {
    ++g_checks;
    if (ok) return;
    ++g_failed;
    std::fprintf(stderr, "FAIL: %s%s%s\n", what.c_str(), got.empty() ? "" : "\n  got: ", got.c_str());
}

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

struct World {
    fs::path dir;
    bus::ManualClock clock{1'796'140'800'000ULL};  // 2026-12-01T16:00:00Z, synthetic
    friends_rig::ScriptedHost host;
    std::unique_ptr<engine::UnifiedServerEngine> eng;
    std::map<std::string, std::uint64_t> sid;

    explicit World(const char* name) : dir(fs::current_path() / name) {
        std::error_code ec;
        fs::remove_all(dir, ec);
        fs::create_directories(dir, ec);
        open(false);
    }
    ~World() {
        if (eng) eng->close();
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
    void open(bool restart) {
        engine::EngineConfig cfg;
        cfg.state_dir = (dir / "state").string();
        cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-0000000f21e5";
        cfg.repo_root.clear();
        cfg.clock_override = &clock;
        cfg.driver_process_host_override = &host;
        cfg.day1_bridge_nova_clis = false;
        eng = std::make_unique<engine::UnifiedServerEngine>(cfg);
        check(eng->open(restart).ok(), "the engine opens");
    }
    void add(const std::string& ai) {
        vault::PqIdentity id;
        (void)eng->vault().create_seat_identity(ai, ai, vault::Owner{"made-up-owner"}, id, /*is_admin=*/true, false);
        std::uint64_t s = 0;
        check(eng->bus().add_ai(ai).ok && eng->bus().open_session(ai, s, "main", "local", true).ok, "add " + ai);
        sid[ai] = s;
        drivers::SessionConfig c;
        c.session_id = std::to_string(s);
        c.ai_name = ai;
        c.harness = drivers::Harness::Mock;
        c.binary = "/bin/mock";
        c.model = "opus";
        c.project_dir = (dir / ai).string();
        fs::create_directories(c.project_dir);
        check(eng->drivers().create_or_update_session(c).is_ok(), "session " + ai);
        start(ai);
    }
    void start(const std::string& ai) {
        const auto st = eng->drivers().start_driver(id(ai));
        check(st.is_ok(), "driver " + ai, st.message());
    }
    std::string id(const std::string& ai) const { return std::to_string(sid.at(ai)); }
    friends_rig::DriverLog& log(const std::string& ai) { return *host.by_cwd.at((dir / ai).string()); }
    const drivers::SessionSnapshot& snap(const std::string& ai) const { return *eng->drivers().session(id(ai)); }
    // The server's loop for a while: past the second between two readings of the friends.
    void run(std::uint64_t ms = 2'000) {
        for (std::uint64_t t = 0; t < ms; t += 500) {
            clock.advance(500);
            (void)eng->tick_bus();
        }
    }
    void says(const std::string& ai, const drivers::proto::DriverMessage& m) {
        log(ai).pending.push_back(drivers::proto::encode_driver_message(m));
        run();
    }
    void done(const std::string& ai) {
        drivers::proto::Done d;
        d.turn = snap(ai).open_turn;
        says(ai, d);
    }
    // The person's prompt, and all the engine wrote to the AI's driver for it.
    std::string person(const std::string& ai, const std::string& text) {
        const std::size_t before = log(ai).written.size();
        const auto st = eng->drivers().submit_prompt(id(ai), text, nullptr, false, clock.now_ms());
        check(st.is_ok(), "the person prompts " + ai, st.message());
        return since(ai, before);
    }
    std::string since(const std::string& ai, std::size_t before) {
        std::string out;
        for (std::size_t i = before; i < log(ai).written.size(); ++i) out += log(ai).written[i] + "\n";
        return out;
    }
    bool in_conversation(const std::string& ai, const std::string& part) const {
        for (const auto& item : snap(ai).transcript) {
            if (has(item.text, part)) return true;
        }
        return false;
    }
    std::string who(const std::string& caller) {
        broker::CallerContext c;
        c.ai_name = caller;
        c.owner = "made-up-owner";
        c.workspace_org = "example-org";
        c.session_id = id(caller);
        return eng->broker().handle_json(c, R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":)"
                                            R"("nexus_bus_status","arguments":{"action":"who"}}})");
    }
};

void a_friend_whose_driver_fails() {
    World w("friends_down");
    w.add("ada");
    w.add("bo");
    w.run();
    check(!has(w.person("ada", "first"), "friend status"), "the first reading tells nothing");
    w.done("ada");
    (void)w.person("bo", "work");
    w.run();
    w.log("bo").exits = 9;
    w.run();
    const std::string next = w.person("ada", "second");
    check(has(next, "second\\n\\nnexus friend status (from nexus itself; no reply is needed):\\n\\n"
                    "Your friends since your last turn:"), "the notes ride after the person's words", next);
    check(has(next, "Bo offline (driver down); zero children running (driver down since "), "ada hears bo is down", next);
    check(has(next, "exited with status 9"), "and why", next);
    check(!w.in_conversation("ada", "friend status") && w.in_conversation("ada", "second"),
          "the notes are never in the conversation");
    w.done("ada");
    const std::string who = w.who("ada");
    check(has(who, "bo\\toffline\\tdriver down since "), "who says bo is offline and why", who);
    check(who.find("ada\\tidle") < who.find("bo\\toffline"), "who lists the online AIs first", who);
    check(!has(w.person("ada", "third"), "offline"), "told once");
}

void out_of_credits_and_back() {
    World w("friends_credits");
    w.add("ada");
    w.add("bo");
    w.run();
    (void)w.person("bo", "work");
    w.run();
    drivers::proto::Error limit;
    limit.code = drivers::proto::ErrorCode::UsageLimit;
    limit.turn = w.snap("bo").open_turn;
    limit.resets_at = w.clock.now_ms() / 1000 + 3600;
    limit.cause = "usage limit reached";
    w.says("bo", limit);
    check(w.snap("bo").credits.out(), "bo is out of credits");
    // Another AI's message carries it too, after its own words.
    const std::size_t before = w.log("ada").written.size();
    bus::SendRequest mail;
    mail.from_session = w.sid.at("bo");
    mail.to = "ada";
    mail.subject = "Results";
    mail.body = "the numbers";
    check(w.eng->bus().send(mail).status.ok, "bo's message is taken");
    w.run();
    const std::string given = w.since("ada", before);
    check(has(given, "the numbers") && has(given, "Bo offline for credits; zero children running") &&
              given.find("the numbers") < given.find("Bo offline"),
          "a message's turn carries the notes after it", given);
    check(!w.in_conversation("ada", "offline for credits"), "and the conversation shows the message alone");
    w.done("ada");
    w.run(3'700'000);
    const std::string back = w.person("ada", "and now");
    check(has(back, "Bo is back online (has credits again)."), "ada hears bo is back", back);
}

void a_message_that_is_stuck() {
    World w("friends_stuck");
    w.add("ada");
    w.add("bo");
    w.run();
    check(w.eng->bus().set_duty("bo", bus::Duty::Off).ok, "bo goes off duty");
    bus::SendRequest mail;
    mail.from_session = w.sid.at("ada");
    mail.to = "bo";
    mail.subject = "Results";
    mail.body = "the numbers";
    const auto sent = w.eng->bus().send(mail);
    check(sent.status.ok, "ada's message is taken");
    w.run(9 * 60'000);
    const std::string early = w.person("ada", "nine minutes on");
    check(has(early, "Bo is off duty; zero children running.") && !has(early, "has not reached its turn"),
          "bo's duty is told at once, the message not yet", early);
    w.done("ada");
    w.run(3 * 60'000);
    const std::string line = "Your message " + sent.message_id + " to bo has not reached its turn after 10 minutes.";
    check(has(w.person("ada", "twelve minutes on"), line), "ada hears her own message is stuck");
    w.done("ada");
    check(w.eng->bus().set_duty("bo", bus::Duty::On).ok, "bo is back");
    w.run(60'000);
    const std::string landed = w.person("ada", "later");
    check(has(landed, "Your message " + sent.message_id + " to bo has now reached its turn."), "and that it landed", landed);
}

void a_new_ai_wakes_its_friends() {
    World w("friends_new");
    w.add("ada");
    w.add("bo");
    w.run();
    (void)w.person("bo", "work");
    w.run();
    const std::size_t ada = w.log("ada").written.size(), bo = w.log("bo").written.size();
    w.add("cy");
    w.run();
    const std::string woken = w.since("ada", ada);
    check(has(woken, "nexus friend status (from nexus itself; no reply is needed)\\n\\nNew AI joined: cy (harness mock, "
                     "model opus). Say hello."), "ada, at rest, is woken for cy", woken);
    check(w.log("ada").written.size() == ada + 1, "in one turn");
    check(w.since("bo", bo).empty(), "bo, at work, is not", w.since("bo", bo));
    w.done("bo");
    check(has(w.since("bo", bo), "New AI joined: cy"), "bo hears it once his turn is over", w.since("bo", bo));
}

void a_kind_turned_off_stays_off() {
    World w("friends_notify");
    w.add("ada");
    w.add("bo");
    w.run();
    const std::string off = "turn-ended,working";
    const std::string said = w.eng->bus().notify("ada", nullptr, &off);
    check(has(said, "\nOff: working, turn-ended."), "notify answers as v1", said);
    (void)w.person("bo", "work");
    w.run();
    w.done("bo");
    w.run(31'000);
    check(!has(w.person("ada", "hello"), "friend status"), "no note of a kind turned off");
    w.eng->close();
    w.open(true);
    check(has(w.eng->bus().notify("ada", nullptr, nullptr), "\nOff: working, turn-ended."), "a restart keeps the choice");
}

}  // namespace

int main() {
    a_friend_whose_driver_fails();
    out_of_credits_and_back();
    a_message_that_is_stuck();
    a_new_ai_wakes_its_friends();
    a_kind_turned_off_stays_off();
    std::printf("engine_friends_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
