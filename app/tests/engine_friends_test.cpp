// The AIs of a running server hear of each other, as v1.0.80 told them (src/sync/hub.cpp serveFriendNotes, deliverBus,
// wakeFriends; land/parity-lines rows 1773, 2800-2813 of hub.cpp). The whole UnifiedServerEngine over scripted drivers and
// a manual clock: a friend whose driver fails, that runs out of credits, comes back, is new, or never took a message
// is in what the engine writes to the other AI's driver at its next turn, once, and never in the conversation.
//
// Before this the engine never read its drivers for the bus: every one of these was silent.
#include "friends_rig.h"

#include "app/broker/mcp_server.h"
#include "app/bus/muted.h"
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
    bool windows = false;  // its sessions are shown in windows, so that they have cursors

    explicit World(const char* name, bool shown = false) : dir(fs::current_path() / name), windows(shown) {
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
        if (windows) cfg.allow_window_prompt = [](const std::string&, const std::string&) { return true; };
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
    const std::string who = w.eng->who("ada", {});
    check(has(who, "\nbo\toffline\tdriver down since ") && has(who, "Z: its driver failed: ") && has(who, "\tlast online 2026-12-01T"),
          "who says bo is offline, why and when he was last online", who);
    check(who.find("\nada\tidle") < who.find("\nbo\toffline"), "who lists the online AIs first", who);
    check(!has(w.eng->who("ada", "live"), "\nbo\t") && !has(w.eng->who("ada", "offline"), "\nada\t"), "live and offline give one half");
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
    // nexus had bo go on at the reset; its credits are back once that turn is answered.
    check(w.snap("bo").open_turn != 0, "bo goes on at the reset");
    drivers::proto::Text said;
    said.turn = w.snap("bo").open_turn;
    said.delta = "going on";
    w.says("bo", said);
    w.done("bo");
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
    check(w.in_conversation("ada", "New AI joined: cy") && !w.in_conversation("ada", "no reply is needed") && w.snap("ada").open_turn_is_peer,
          "the person sees the note, without nexus's heading, and it is no prompt of theirs");
    check(w.since("bo", bo).empty(), "bo, at work, is not", w.since("bo", bo));
    w.done("bo");
    check(has(w.since("bo", bo), "New AI joined: cy"), "bo hears it once his turn is over", w.since("bo", bo));
}

// who <name>: every line v1 gave (src/sync/hub.cpp:1108-1206).
void who_tells_one_ai_in_full() {
    World w("friends_who");
    w.add("ada");
    w.add("bo");
    w.run();
    bus::SendRequest mail;
    mail.from_session = w.sid.at("ada");
    mail.to = "bo";
    mail.subject = "Results";
    mail.body = "the numbers";
    const auto first = w.eng->bus().send(mail);
    w.run();
    drivers::proto::Tool tool;
    tool.turn = w.snap("bo").open_turn;
    tool.name = "Bash";
    tool.summary = "cat /work/private.txt";
    w.says("bo", tool);
    drivers::proto::ChildAgents children;
    children.count = 4;
    children.labels = {"review the diff", "", "review the diff", ""};
    w.says("bo", children);
    drivers::proto::Quota quota;
    quota.minutes = 300;
    quota.used_percent = 37;
    w.says("bo", quota);
    w.eng->bus().set_said("bo", {"the parser", "busy"});
    check(w.eng->bus().set_duty("bo", bus::Duty::Available).ok, "bo goes available");
    const auto second = w.eng->bus().send(mail);
    w.run(5'000);
    const std::string who = w.eng->who("ada", "bo");
    const std::string id = w.id("bo");
    for (const std::string& line : std::vector<std::string>{
             "\nbo\tworking\tpips 5\tfor ", "\tavailable\n", "\nbo\tgoal\tnone\n", "\nbo\tmodel\topus\teffort default\n",
             "\nbo\tsession\tnexus-bo-" + id + "\tmain\tmodel opus\teffort default\tpip blue since ",
             "\nbo\taccount\tnone\tcredits 5h 63% left\n", "\nbo\ttool\tBash\tfor ",
             "\nbo\twaiting\t1 messages from other AIs\n", "\nbo\trestarts today\t0\n",
             "\nbo\tlast driver end\tnone since this server started\n", "\nbo\tsays\tthe parser\tbusy for new work\n",
             "\nbo\tseat\tadmin\n", "\nbo\tsub-agents\tat most 1024 at once\t4 children running now\n",
             "\nbo\tfrom you\t" + second.message_id + "\tsent ", "; held by Nexus, not yet given to bo's driver; not yet in a turn\n",
             "\nbo\tfrom you\t" + first.message_id + "\tsent ", "; delivered in a turn at ",
             "\nbo\tchild\treview the diff (2 running)\tin nexus-bo-" + id + "\n",
             "\nbo\tchild\t2 unlabelled: background programs, or sub-agents their harness gave no label\tin nexus-bo-" + id}) {
        check(has(who, line), "who bo has: " + line.substr(1), who);
    }
    check(!has(who, "private.txt"), "never a tool's arguments");
    check(w.eng->who("ada", "zed") ==
              "No AI named zed is in this nexus or your message bus roster. nexus_bus_status who lists them.", "an unknown name");
    // Its driver ends with work open and no mail waiting, which would start it at once; the next start recovers it.
    drivers::proto::ChildAgents none;
    w.says("bo", none);
    w.done("bo");
    check(w.snap("bo").open_turn != 0 && has(w.eng->who("ada", "bo"), "\nbo\twaiting\t0 messages"), "the second message has its turn");
    w.log("bo").exits = 9;
    w.run();
    check(has(w.eng->who("ada", "bo"), "\tpip red since ") && has(w.eng->who("ada", "bo"), "Z: its driver is down: its driver failed: "),
          "a broken tab's pip is red, and why", w.eng->who("ada", "bo"));
    w.start("bo");
    (void)w.person("bo", "again");
    w.run();
    const std::string after = w.eng->who("ada", "bo");
    check(has(after, "\nbo\trestarts today\t1\n") &&
              has(after, "\nbo\tlast driver end\texited with status 9: it ended by itself, with nobody ending it\n"),
          "how the last driver ended, and the restart", after);
}

// nexus_own list is the caller's whole ledger, as v1: its mail on the bus too, not what it declared alone.
void own_list_is_the_ledger() {
    World w("friends_own");
    w.add("ada");
    w.add("bo");
    w.run();
    check(w.eng->bus().set_duty("bo", bus::Duty::Off).ok, "bo goes off duty");
    bus::SendRequest mail;
    mail.from_session = w.sid.at("ada");
    mail.to = "bo";
    mail.subject = "Results";
    mail.body = "the numbers";
    check(w.eng->bus().send(mail).status.ok, "ada's message is taken");
    broker::CallerContext ada;
    ada.ai_name = "ada";
    ada.owner = "made-up-owner";
    ada.workspace_org = "example-org";
    ada.session_id = w.id("ada");
    const std::string list = w.eng->broker().handle_json(
        ada, R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"nexus_own","arguments":{"action":"list"}}})");
    check(!has(list, "Nothing is in flight"), "with a message out, something is");
    check(has(list, "[nexus: your ledger]") && has(list, "Results") && has(list, "bo is off duty"), "the list is v1's ledger", list);
    // With nothing but declared work, it is not said that nothing is in flight.
    broker::CallerContext bo = ada;
    bo.ai_name = "bo";
    bo.session_id = w.id("bo");
    (void)w.eng->broker().handle_json(
        bo, R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"nexus_own","arguments":{"action":"declare","what":"a benchmark"}}})");
    const std::string declared = w.eng->broker().handle_json(
        bo, R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"nexus_own","arguments":{"action":"list"}}})");
    check(has(declared, "a benchmark") && !has(declared, "You sent, not yet"), "bo's list has what he declared", declared);
    check(!has(declared, "Nothing is in flight"), "and does not say that nothing is in flight", declared);
}

// The server reads its roster when it starts: an AI the bus did not know before is told then, and nothing else is.
void an_ai_added_while_the_server_was_down() {
    friends_rig::Rig rig;
    rig.add("ada");
    rig.add("bo");
    rig.mail->new_at_start({"bo"});
    rig.observe();
    const auto notes = rig.mail->friend_notes_ready("ada").notes;
    check(notes.size() == 1 && has(notes[0], "New AI joined: bo (harness mock). Say hello."), "ada hears of bo",
          notes.empty() ? "" : notes[0]);
    check(rig.mail->friend_notes_ready("bo").notes.empty(), "bo hears of nobody");
}

// An account's usage is what was last read of it, by whichever of its sessions, and never another account's.
void usage_is_the_accounts_last_report() {
    unsigned used = 0;
    engine::FriendFactsConfig config;
    config.usage = [&](const std::string& account) -> std::optional<drivers::AccountUsage> {
        if (account != "shared" || used == 0) return std::nullopt;
        return drivers::AccountUsage{account, {{drivers::UsageBook::kLimitMinutes, "", 100, 0}, {300, "", used, 0}}, false, ""};
    };
    engine::FriendFacts facts{std::move(config)};
    drivers::SessionSnapshot one, two;
    one.config.ai_name = "ada";
    two.config.ai_name = "bo";
    one.config.account = two.config.account = "shared";
    std::uint64_t now = 1'796'000'000'000;
    const auto look = [&] {
        facts.session_seen(one, 1, true, drivers::SessionActivity::Idle, now);
        facts.session_seen(two, 2, true, drivers::SessionActivity::Idle, now);
        return facts.read(now += 1000);
    };
    (void)look();
    used = 50;
    check(look()[0].least_left == 50u, "the limit's own mark is no window");
    used = 100;
    for (int i = 0; i < 3; ++i) {
        const auto read = look();
        check(read.size() == 2 && read[0].least_left == 0u && read[1].least_left == 0u && read[0].offline == "0% credits left (5h 0% left)",
              "both sessions of the account read the same");
    }
    two.config.account = "other";
    const auto moved = look();
    check(!moved[1].least_left && moved[1].offline.empty(), "a session that changed its account brings no usage with it");
    // Offline since then: the last time it was seen online stays.
    const auto before = look()[0].last_online_ms;
    now += 3'600'000;
    check(before && look()[0].last_online_ms == before, "last online stays where it was while it is offline");
}

// A failed health check is told as it is found, with its own time, and the tab says the same.
void a_failed_health_check() {
    bool fails = false;
    engine::FriendFactsConfig config;
    config.not_ready = [&](const std::string&) { return fails ? std::string("its health check cwd failed: ENOENT") : std::string(); };
    engine::FriendFacts facts{config};
    drivers::SessionSnapshot snap;
    snap.config.ai_name = "bo";
    std::uint64_t now = 1'796'000'000'000;
    facts.session_seen(snap, 1, true, drivers::SessionActivity::Idle, now);
    (void)facts.read(now);
    (void)facts.take_changed();
    now += 3'600'000;
    fails = true;
    facts.session_seen(snap, 1, true, drivers::SessionActivity::Idle, now);
    check(facts.take_changed(), "a check that fails is a change");
    const auto read = facts.read(now);
    check(read[0].state == "down" && read[0].offline == "driver down since " + bus::utc_time(now) + ": its health check cwd failed: ENOENT",
          "down from when the check failed", read[0].offline);
    check(facts.down(1) == "its health check cwd failed: ENOENT", "and the tab says why");
}

// /clear is told as such, and is no recovery of the driver that ended before it.
void a_clear_is_no_recovery() {
    friends_rig::Rig rig;
    rig.add("ada");
    rig.add("bo");
    rig.observe();
    (void)rig.person("bo", "one");
    rig.observe();
    rig.log("bo").exits = 9;
    rig.poll("bo");
    rig.observe();
    rig.start("bo");
    (void)rig.person("bo", "two");
    rig.observe();
    check(rig.facts->read(rig.clock.now_ms())[1].restarts_today == 1, "one recovery");
    check(rig.sessions->clear_session_context(rig.id("bo")).is_ok(), "clear");
    rig.observe();
    rig.start("bo");
    rig.observe();
    const auto read = rig.facts->read(rig.clock.now_ms())[1];
    check(read.restarts_today == 1 && read.context_resets == 1, "still one, and one clear",
          std::to_string(read.restarts_today) + " restarts, " + std::to_string(read.context_resets) + " clears");
}

// A driver the person's stop ended, its turn over since friends last looked, is no recovery at the next prompt.
void a_stop_is_no_recovery() {
    friends_rig::Rig rig;
    rig.add("ada");
    rig.add("bo");
    (void)rig.person("bo", "one");
    rig.observe();
    check(rig.sessions->blank_slate(rig.id("bo")).is_ok(), "stop");
    rig.done("bo");
    check(!rig.snap("bo").driver_alive && !rig.snap("bo").driver_down, "its driver ends with the turn");
    rig.observe();
    check(rig.facts->read(rig.clock.now_ms())[1].last_end ==
              "ended after the person's stop, to clear its harness's own tasks and timers", "and friends read why");
    (void)rig.person("bo", "two");
    rig.observe();
    check(rig.snap("bo").driver_alive && rig.facts->read(rig.clock.now_ms())[1].restarts_today == 0, "no restart is counted");
}

// What changed a moment ago is on the turn that opens now, though the bus read its friends less than a second before.
void a_turn_carries_the_latest_news() {
    World w("friends_latest");
    w.add("ada");
    w.add("bo");
    (void)w.person("bo", "work");
    w.run();
    w.log("bo").exits = 9;
    w.clock.advance(100);
    (void)w.eng->tick_bus();
    check(has(w.person("ada", "now"), "Bo offline (driver down)"), "a tenth of a second on, ada hears it");
}

// Restarted by the person and waiting for their prompt, its mail held: its stop is not over.
void a_restarted_ai_is_still_stopped() {
    friends_rig::Rig rig;
    rig.add("ada");
    rig.add("bo");
    rig.observe();
    check(rig.mail->stop_by_person("bo").ok, "stop");
    rig.observe();
    check(rig.mail->hold_for_person("bo").ok, "a restart is ready");
    rig.observe();
    check(has(rig.mail->who_for("ada", {}, rig.facts->read(rig.clock.now_ms())), "\nbo\tstopped\t"), "who says stopped");
    rig.clock.advance(bus::kCoalesceMs);
    const auto notes = rig.mail->friend_notes_ready("ada").notes;
    check(notes.size() == 1 && has(notes[0], "bo is stopped") && !has(notes[0], "prompted again"), "friends are not told it is over");
    check(rig.mail->prompted_by_person("bo").ok, "the person prompts");
    rig.observe();
    check(has(rig.mail->friend_notes_ready("ada").notes[0], "bo was prompted again: its stop is over."), "and then they are");
}

// A turn the harness wakes itself for carries the notes too, its wake with words or without (v1 supervisor.cpp:2414).
void a_wake_carries_the_notes() {
    for (const char* words : {"your sub-agent is done", ""}) {
        friends_rig::Rig rig;
        rig.add("ada");
        rig.add("bo");
        rig.observe();
        (void)rig.person("bo", "work");
        rig.observe();
        rig.log("bo").exits = 9;
        rig.poll("bo");
        rig.observe();
        const std::size_t before = rig.log("ada").written.size();
        drivers::proto::Wake wake;
        wake.prompt = words;
        rig.says("ada", wake);
        const auto& log = rig.log("ada").written;
        check(log.size() == before + 1 && has(log.back(), words) && has(log.back(), "Bo offline (driver down)"),
              std::string("a wake with \"") + words + "\" carries the notes", log.empty() ? "" : log.back());
        check(rig.mail->friend_notes_ready("ada").notes.empty(), "and they are given");
    }
}

// News nobody asked for is not kept as the person's prompt is: refused by the driver it opens nothing, waits in no queue, shows
// nothing, and stays with the bus, which gives it once when the driver takes it.
void refused_news_opens_nothing() {
    friends_rig::Rig rig;
    rig.add("ada");
    rig.observe();
    rig.add("cy");
    rig.observe();
    rig.clock.advance(2 * bus::kCoalesceMs);
    const auto written = rig.log("ada").written.size();
    rig.log("ada").refuse_writes = true;
    for (int i = 0; i < 3; ++i) {
        check(rig.wake_one().empty(), "refused news wakes nobody");
        rig.poll("ada");
        const auto& s = rig.snap("ada");
        check(s.open_turn == 0 && s.queue.empty() && s.transcript.empty() && !s.wake_pending && s.held_wake.empty(),
              "it opens no turn, waits in no queue and shows nothing");
        check(rig.sessions->shown_activity(rig.id("ada"), rig.clock.now_ms()) == drivers::SessionActivity::Idle,
              "and she is not shown at work");
        rig.clock.advance(1'000);
    }
    check(rig.log("ada").written.size() == written, "nothing was written");
    check(!rig.mail->friend_notes_ready("ada").notes.empty(), "the bus still holds it");
    rig.log("ada").refuse_writes = false;
    check(rig.wake_one() == "ada" && rig.snap("ada").open_turn != 0, "it goes once the driver takes it");
    check(rig.log("ada").written.size() == written + 1 && has(rig.log("ada").written.back(), "cy"), "once");
    check(rig.wake_one().empty() && rig.mail->friend_notes_ready("ada").notes.empty(), "and is given");
}

// A usage report in a harness's meter counts as any other.
void a_meters_quota_is_a_report() {
    friends_rig::Rig rig;
    rig.add("ada");
    rig.observe();
    drivers::proto::MeterUpdate meter;
    drivers::proto::Quota quota;
    quota.minutes = 300;
    quota.used_percent = 96;
    meter.quota = {quota};
    rig.says("ada", meter);
    rig.look("ada");
    check(rig.facts->read(rig.clock.now_ms())[0].least_left == 4u, "4% left is read from the meter");
}

// A driver nexus stopped did not end by itself.
void nexus_says_what_it_ended() {
    World w("friends_ended");
    w.add("ada");
    w.add("bo");
    w.run();
    (void)w.person("bo", "work");
    w.run();
    check(w.eng->drivers().handle_driver_crash(w.id("bo"), "its place changed").is_ok(), "nexus ends bo's driver");
    w.run();
    const std::string who = w.eng->who("ada", "bo");
    check(has(who, "\nbo\tlast driver end\tended by nexus: its place changed\n"), "who says nexus ended it", who);
    // One stopped for a line longer than nexus reads, whose exit is seen like any other's.
    w.start("bo");
    (void)w.person("bo", "again");
    w.log("bo").oversized.push_back({});
    w.run();
    const std::string over = w.eng->who("ada", "bo");
    check(has(over, ": ended by nexus: The harness sent an RPC line longer than the ") && !has(over, "ended by itself"),
          "nor did one stopped for a line too long", over);
}

void a_kind_turned_off_stays_off() {
    World w("friends_notify");
    w.add("ada");
    w.add("bo");
    w.run();
    const std::string off = "turn-ended,working";
    // The bus's own record keeps the shape an older build reads: the choice has a record of its own.
    const auto meta = [&] { return w.eng->store().get("bus.meta", "state")->value; };
    const auto before = meta();
    const std::string said = w.eng->bus().notify("ada", nullptr, &off);
    check(meta() == before && w.eng->store().get(bus::kMutedKind, "ada").has_value(), "a choice leaves the bus's record as it was");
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

// At rest with a declaration of its own an AI shows at work in the windows, and to its friends too (v1 src/sync/hub.cpp:5734):
// they are told that it ended its turn once that ends, not before, and a wait that comes and goes is one line. No turn opens.
void what_an_ai_waits_on_shows_at_work() {
    World w("friends_waits", true);
    w.add("ada");
    w.add("bo");
    w.run();
    (void)w.person("bo", "work");
    jobs::OwnedEntry own;
    check(w.eng->owned_ledger().declare("bo", "a run", "", "", own, {}, w.sid.at("bo")).ok(), "bo declares");
    w.done("bo");
    w.run(31'000);
    std::string who = w.eng->who("ada", "bo");
    check(has(who, "bo\tworking\tpips 1\t") && has(who, "\tpip blue since ") &&
              has(who, ": pending work it waits on: a wake, a ledger declaration or a reply"),
          "who shows it at work, and why", who);
    const std::size_t before = w.log("ada").written.size();
    for (int i = 0; i < 4; ++i) {
        check(w.eng->owned_ledger().release("bo", own.id).ok(), "bo releases");
        w.run();
        check(has(w.eng->who("ada", "bo"), "bo\tidle\tpips 0\t"), "then it is idle");
        check(w.eng->owned_ledger().declare("bo", "a run", "", "", own, {}, w.sid.at("bo")).ok(), "and declares again");
        w.run();
    }
    check(w.eng->owned_ledger().release("bo", own.id).ok(), "bo is done");
    w.run(31'000);
    who = w.eng->who("ada", "bo");
    check(has(who, "bo\tidle\tpips 0\t") && has(who, "\tpip grey since "), "at rest", who);
    check(w.log("ada").written.size() == before, "none of it opens a turn of a friend");
    const std::string told = w.person("ada", "hello");
    std::size_t lines = 0;
    for (std::size_t at = told.find("bo is "); at != std::string::npos; at = told.find("bo is ", at + 1)) ++lines;
    for (std::size_t at = told.find("Bo is "); at != std::string::npos; at = told.find("Bo is ", at + 1)) ++lines;
    check(lines <= 1, "and it is one line at the friend's next turn", told);
}

}  // namespace

int main() {
    what_an_ai_waits_on_shows_at_work();
    a_friend_whose_driver_fails();
    out_of_credits_and_back();
    a_message_that_is_stuck();
    a_new_ai_wakes_its_friends();
    who_tells_one_ai_in_full();
    own_list_is_the_ledger();
    an_ai_added_while_the_server_was_down();
    usage_is_the_accounts_last_report();
    a_failed_health_check();
    a_clear_is_no_recovery();
    a_stop_is_no_recovery();
    a_turn_carries_the_latest_news();
    a_restarted_ai_is_still_stopped();
    a_wake_carries_the_notes();
    refused_news_opens_nothing();
    a_meters_quota_is_a_report();
    nexus_says_what_it_ended();
    a_kind_turned_off_stays_off();
    std::printf("engine_friends_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
