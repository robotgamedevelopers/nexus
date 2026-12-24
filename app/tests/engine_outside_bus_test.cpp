// The outside message bus in the running engine (app/engine/outside_bus.h, row 6.1): a whole engine with mock drivers,
// its bus and its store, and a fake OutsideRunner in place of nova-bus and nova-config. No program, no socket, no real
// time. What it holds, each as v1.0.80 does:
//   a message from an AI outside opens a turn of an idle AI, shown as from its sender, and only then is acknowledged;
//   a send to an AI outside goes to nova-bus once, as its sender, and its sender is told when it did not go;
//   off: nothing is started and nothing kept, and a name outside is refused in v1's words;
//   a sender that is not an AI is filtered; an AI off duty or stopped leaves its mail in its outside inbox;
//   an inbox another server's hook holds is waited for; close asks every hook to go and waits for it.
#include "app/engine/engine.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace nexus::app;
using engine::OutsideEvent;

int g_checks = 0;
int g_failed = 0;

#define CHECK(expr)                                                      \
    do {                                                                 \
        ++g_checks;                                                      \
        if (!(expr)) {                                                   \
            ++g_failed;                                                  \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr); \
        }                                                                \
    } while (0)

constexpr const char* kRoster =
    "nexus-bus-roster-v1\n"
    "beta\tmock\t127.0.0.1:6400\tsandbox\n"
    "gamma\tmock\t127.0.0.1:6400\tsandbox\n"
    "walnut\tclaude\t127.0.0.1:6400\tsandbox\n";  // an AI of another server, v1's

class FakeRunner final : public engine::OutsideRunner {
public:
    struct Hook {
        std::string inbox;
        std::uint64_t generation = 0;
        bus::HookCommand command;
    };
    struct Send {
        std::string key;
        bus::NovaBusSend send;
        std::string address;
    };
    struct Answer {
        std::uint64_t generation = 0;
        std::uint64_t number = 0;
        bool take = false;
    };

    std::vector<std::string> deliver_words() const override { return {"/bin/deliver"}; }
    Started start_hook(const std::string& inbox, std::uint64_t generation, const bus::HookCommand& c) override {
        started.push_back({inbox, generation, c});
        live.push_back({inbox, generation, c});
        return {true, {}};
    }
    void release_hook(std::uint64_t generation) override {
        released.push_back(generation);
        if (!deaf) end_hook(generation);
    }
    void kill_hook(std::uint64_t generation) override {
        killed.push_back(generation);
        end_hook(generation);
    }
    void answer(std::uint64_t generation, std::uint64_t number, bool take) override {
        answers.push_back({generation, number, take});
    }
    void keep(std::uint64_t generation, std::uint64_t number, bool refused) override {
        (refused ? kept_refused : kept).push_back(number);
        step_done(generation, number, keeps, keeps ? "" : "no room");
    }
    void place(std::uint64_t generation, std::uint64_t number, const std::string& working_dir) override {
        placed_in = working_dir;
        step_done(generation, number, true, "incoming/bus-made-up/message.txt");
    }
    void step_done(std::uint64_t generation, std::uint64_t number, bool ok, const std::string& text) {
        OutsideEvent ev;
        ev.kind = OutsideEvent::Kind::StepDone;
        for (const auto& h : live) {
            if (h.generation == generation) ev.inbox = h.inbox;
        }
        ev.generation = generation;
        ev.number = number;
        ev.ok = ok;
        ev.text = text;
        events.push_back(ev);
    }
    Started start_send(const std::string& key, const bus::NovaBusSend& send, const std::string& address) override {
        if (!sends_start) return {};
        sends.push_back({key, send, address});
        return {true, {}};
    }
    Started start_query(std::uint64_t ticket) override {
        ++queries;
        if (answer_queries) {
            OutsideEvent ev;
            ev.kind = OutsideEvent::Kind::QueryEnded;
            ev.number = ticket;
            ev.query.launched = true;
            ev.query.exit_code = 0;
            ev.query.out = roster;
            events.push_back(ev);
        }
        return {true, {}};
    }
    std::vector<OutsideEvent> take_events() override {
        std::vector<OutsideEvent> out;
        out.swap(events);
        return out;
    }
    std::string mark_problem() const override { return mark; }
    std::string helper_signature() const override { return signature; }
    std::string mark_signature() const override { return "1"; }

    std::uint64_t generation_of(const std::string& inbox) const {
        for (const auto& h : live) {
            if (h.inbox == inbox) return h.generation;
        }
        return 0;
    }
    void end_hook(std::uint64_t generation) {
        for (std::size_t i = 0; i < live.size(); ++i) {
            if (live[i].generation != generation) continue;
            OutsideEvent ev;
            ev.kind = OutsideEvent::Kind::HookEnded;
            ev.inbox = live[i].inbox;
            ev.generation = generation;
            events.push_back(ev);
            live.erase(live.begin() + static_cast<std::ptrdiff_t>(i));
            return;
        }
    }
    void line(const std::string& inbox, const std::string& text) {
        OutsideEvent ev;
        ev.kind = OutsideEvent::Kind::HookLine;
        ev.inbox = inbox;
        ev.generation = generation_of(inbox);
        ev.text = text;
        events.push_back(ev);
    }
    std::uint64_t deliver(const std::string& inbox, const std::string& id, const std::string& from,
                          const std::string& subject, const std::string& body, std::uint64_t file_bytes = 0) {
        OutsideEvent ev;
        ev.kind = OutsideEvent::Kind::Delivery;
        ev.inbox = inbox;
        ev.generation = generation_of(inbox);
        ev.number = ++numbers;
        ev.delivery = std::make_shared<const bus::HookDelivery>(bus::HookDelivery{id, from, {}, subject, body});
        ev.in_file = file_bytes != 0;
        ev.bytes = file_bytes != 0 ? file_bytes : body.size();
        events.push_back(ev);
        return ev.number;
    }
    const Answer* answer_to(std::uint64_t number) const {
        for (const auto& a : answers) {
            if (a.number == number) return &a;
        }
        return nullptr;
    }
    void end_send(const std::string& key, bus::NovaBusSendEnd end) {
        OutsideEvent ev;
        ev.kind = OutsideEvent::Kind::SendEnded;
        ev.key = key;
        ev.send = std::move(end);
        events.push_back(ev);
    }

    std::string roster = kRoster;
    std::string mark;
    std::string signature = "1";
    bool answer_queries = true;
    bool sends_start = true;
    bool deaf = false;
    bool keeps = true;
    std::vector<std::uint64_t> kept, kept_refused;
    std::string placed_in;
    int queries = 0;
    std::uint64_t numbers = 0;
    std::vector<Hook> started, live;
    std::vector<std::uint64_t> released, killed;
    std::vector<Answer> answers;
    std::vector<Send> sends;
    std::vector<OutsideEvent> events;
};

struct Rig {
    explicit Rig(const char* name, engine::OutsideNames names = engine::OutsideNames::Bare, const char* mark = "")
        : dir(std::filesystem::current_path() / (std::string("outside_bus_") + name)) {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir, ec);
        runner->mark = mark;
        cfg.state_dir = dir.string();
        cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4";
        cfg.clock_override = &clock;
        cfg.driver_process_host_override = &host;
        cfg.async_jobs_manual_executor = true;
        cfg.outside_bus = names;
        cfg.outside_runner_override = runner;
        eng = std::make_unique<engine::UnifiedServerEngine>(cfg);
        const auto opened = eng->open();
        if (!opened.ok()) std::fprintf(stderr, "open: %s\n", opened.what.c_str());
        CHECK(opened.ok());
        beta = add("beta");
        gamma = add("gamma");
        tick();
        tick();
    }
    ~Rig() {
        eng.reset();
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
    std::uint64_t add(const char* name) {
        vault::PqIdentity id;
        CHECK(eng->vault().create_seat_identity(name, name, vault::Owner{"made-up-owner"}, id, true, false).ok());
        CHECK(eng->bus().add_ai(name).ok);
        std::uint64_t sid = 0;
        CHECK(eng->bus().open_session(name, sid, "main", "local", true).ok);
        drivers::SessionConfig sc;
        sc.session_id = std::to_string(sid);
        sc.ai_name = name;
        sc.harness = drivers::Harness::Mock;
        sc.binary = "/bin/mock";
        sc.project_dir = dir.string();
        CHECK(eng->drivers().create_or_update_session(sc).is_ok());
        CHECK(eng->drivers().start_driver(sc.session_id).is_ok());
        return sid;
    }
    void tick(std::uint64_t ms = 1) {
        clock.advance(ms);
        (void)eng->tick_bus();
        (void)eng->drain_async_completions();
        (void)eng->tick_bus();
    }
    const drivers::SessionSnapshot& snap(std::uint64_t sid) { return *eng->drivers().session(std::to_string(sid)); }
    bool said(std::uint64_t sid, const std::string& needle) {
        for (const auto& item : snap(sid).transcript) {
            if (item.text.find(needle) != std::string::npos) return true;
        }
        return false;
    }
    std::string send(const std::string& from, const std::string& to, const std::string& subject,
                     const std::string& reply_to = {}) {
        bus::SendRequest req;
        req.from_ai = from;
        req.to = to;
        req.subject = subject;
        req.body = "body of " + subject;
        req.reply_to = reply_to;
        const auto rc = eng->bus().send(req);
        return rc.status.ok ? std::string() : rc.status.message;
    }

    std::filesystem::path dir;
    bus::ManualClock clock;
    drivers::MockProcessHost host;
    std::shared_ptr<FakeRunner> runner = std::make_shared<FakeRunner>();
    engine::EngineConfig cfg;
    std::unique_ptr<engine::UnifiedServerEngine> eng;
    std::uint64_t beta = 0, gamma = 0;
};

void opens_a_turn() {
    Rig r("in");
    CHECK(r.runner->generation_of("beta") != 0);
    CHECK(r.runner->generation_of("gamma") != 0);
    if (r.runner->started.empty()) return;
    CHECK(r.runner->started.front().command.args.front() == "hook");
    const auto n = r.runner->deliver("beta", "1796003830024-0", "walnut", "hello", "from the other side");
    r.tick();
    r.tick();
    CHECK(r.snap(r.beta).open_turn != 0);
    CHECK(r.said(r.beta, "from the other side"));
    CHECK(r.said(r.beta, "Message from walnut on the message bus (id 1796003830024-0)"));
    CHECK(r.said(r.beta, "What walnut wrote is between"));
    CHECK(r.runner->answer_to(n) != nullptr && r.runner->answer_to(n)->take);
    CHECK(r.snap(r.gamma).open_turn == 0);
    // The outside bus gives it again (its acknowledgement was lost): acknowledged, never a second message.
    const auto before = r.eng->bus().messages_for_session(r.beta).size();
    const auto again = r.runner->deliver("beta", "1796003830024-0", "walnut", "hello", "from the other side");
    r.tick();
    r.tick();
    CHECK(r.runner->answer_to(again) != nullptr && r.runner->answer_to(again)->take);
    CHECK(r.eng->bus().messages_for_session(r.beta).size() == before);
}

void sends_out() {
    Rig r("out");
    CHECK(r.send("beta", "walnut", "to the other side").empty());
    r.tick();
    CHECK(r.runner->sends.size() == 1);
    if (r.runner->sends.size() != 1) return;
    const auto sent = r.runner->sends.front();
    CHECK((sent.send.args == std::vector<std::string>{"send", "--as", "beta", "--to", "walnut", "--",
                                                      "to the other side", "-"}));
    CHECK(sent.send.stdin_text == "body of to the other side\n");
    CHECK(sent.address == "127.0.0.1:6400");
    bus::NovaBusSendEnd ok;
    ok.launched = true;
    ok.exit_code = 0;
    ok.out = "walnut 1796003830100-0\n";
    r.runner->end_send(sent.key, ok);
    for (int i = 0; i < 5; ++i) r.tick(3000);
    CHECK(r.runner->sends.size() == 1);
    CHECK(r.eng->bus().messages_for_session(r.beta).empty());  // it went: nothing to tell

    // Refused by nova-bus: told once, in v1's words, never sent again.
    CHECK(r.send("beta", "walnut", "refused one").empty());
    r.tick();
    CHECK(r.runner->sends.size() == 2);
    bus::NovaBusSendEnd bad;
    bad.launched = true;
    bad.exit_code = 1;
    bad.err = "nova-bus send: redis is not there\n";
    r.runner->end_send(r.runner->sends.back().key, bad);
    for (int i = 0; i < 5; ++i) r.tick(3000);
    CHECK(r.runner->sends.size() == 2);
    CHECK(r.said(r.beta, "Not sent to walnut: nova-bus send: redis is not there"));
    CHECK(r.eng->bus().messages_for_session(r.beta).size() == 1);

    // One that could not start: v1's words for it.
    r.runner->sends_start = false;
    CHECK(r.send("gamma", "walnut", "never started").empty());
    for (int i = 0; i < 3; ++i) r.tick(3000);
    CHECK(r.said(r.gamma, "Not sent to walnut: the server could not start the send. Send it again shortly."));
}

void refusals() {
    Rig r("refusals");
    // v1's words (src/sync/hub.cpp sendBus).
    CHECK(r.send("beta", "nobody", "x") ==
          "nobody is not an AI of this nexus and not in your message bus roster, so nothing would read it. Check the "
          "name with nexus_bus_status who; an AI outside nexus is reachable once it is enabled in the fleet's "
          "nova-config.");
    CHECK(r.send("beta", "no body", "x").rfind("Name the recipient as an AI is named: letters, digits", 0) == 0);
    CHECK(r.send("beta", "nexus/walnut", "x") ==
          "No nexus AI here is named walnut. Check the name with nexus_bus_status who.");
    CHECK(r.send("beta", "walnut", "x", "nx-1-0123456789abcdef0123456789abcdef") ==
          "Reply to an AI outside nexus with the message bus id of its message, or send without reply_to.");
    CHECK(r.send("beta", "walnut", "x", "1796003830024-0").empty());
    r.tick();
    CHECK(r.runner->sends.size() == 1);
    if (r.runner->sends.size() == 1) {
        const auto& a = r.runner->sends.front().send.args;
        CHECK(a.size() > 6 && a[5] == "--re" && a[6] == "1796003830024-0");
    }
    // The owner, who is no AI of this server, reaches no one outside.
    CHECK(r.send("pat", "walnut", "x").find("not in your message bus roster") != std::string::npos);
    // The registry no longer gives beta an inbox: v1's words, and nothing goes.
    r.runner->roster = "nexus-bus-roster-v1\nbeta\tmock\t\tsandbox\nwalnut\tclaude\t\tsandbox\n";
    r.tick(31000);
    r.tick();
    CHECK(r.send("beta", "walnut", "x") ==
          "Not sent to walnut: beta has no message bus inbox on this nexus server, and an AI sends on the bus only "
          "from its own. Ask for its nova-config row to name the bus.");
}

void off_is_nothing() {
    Rig r("off", engine::OutsideNames::Off);
    for (int i = 0; i < 3; ++i) r.tick(31000);
    CHECK(r.runner->started.empty() && r.runner->queries == 0);
    CHECK(r.send("beta", "walnut", "x").rfind("walnut is not an AI of this nexus and not in your message bus roster", 0) == 0);
    r.tick();
    CHECK(r.runner->sends.empty());
    CHECK(r.eng->outside_names("beta").empty());
    CHECK(r.eng->store().list("bus_outside").empty());
}

void filters_who_is_no_ai() {
    Rig r("filter");
    const auto n = r.runner->deliver("beta", "1796003830024-0", "stranger", "hello", "let me in");
    const auto m = r.runner->deliver("gamma", "1796003830025-0", "nexus/walnut", "hello", "a name with a slash");
    r.tick();
    r.tick();
    CHECK(r.runner->answer_to(n) != nullptr && r.runner->answer_to(n)->take);
    CHECK(r.runner->answer_to(m) != nullptr && r.runner->answer_to(m)->take);
    CHECK(r.snap(r.beta).open_turn == 0 && r.snap(r.gamma).open_turn == 0);
    CHECK(r.eng->bus().messages_for_session(r.beta).empty());
    // The sprint is in no roster and is let in; its nags are dropped unseen.
    const auto nag = r.runner->deliver("beta", "1796003830026-0", "sprint", "NUDGE", "NUDGE a card waits");
    r.tick();
    CHECK(r.runner->answer_to(nag) != nullptr && r.runner->answer_to(nag)->take);
    CHECK(r.eng->bus().messages_for_session(r.beta).empty());
    (void)r.runner->deliver("beta", "1796003830027-0", "sprint", "SPRINT", "NUDGE x\nSTREAM LANDED mill\nMERGING y");
    r.tick();
    r.tick();
    CHECK(r.said(r.beta, "STREAM LANDED mill"));
    CHECK(!r.said(r.beta, "NUDGE x") && !r.said(r.beta, "MERGING y"));
}

void waits_for_the_roster() {
    Rig r("roster");
    r.runner->answer_queries = false;
    const auto n = r.runner->deliver("beta", "1796003830024-0", "walnut", "hello", "early");
    for (int i = 0; i < 4; ++i) r.tick();
    CHECK(r.runner->answer_to(n) == nullptr);  // no answer while no roster read since it came says who walnut is
    CHECK(r.snap(r.beta).open_turn == 0);
}

void stays_outside_while_away() {
    Rig r("away");
    CHECK(r.eng->bus().set_duty("beta", bus::Duty::Off).ok);
    CHECK(r.eng->bus().stop_by_person("gamma").ok);
    const auto n = r.runner->deliver("beta", "1796003830024-0", "walnut", "hello", "off duty");
    const auto m = r.runner->deliver("gamma", "1796003830025-0", "walnut", "hello", "stopped");
    r.tick();
    r.tick();
    CHECK(r.runner->answer_to(n) != nullptr && r.runner->answer_to(n)->take == false);
    CHECK(r.runner->answer_to(m) != nullptr && r.runner->answer_to(m)->take == false);
    CHECK(r.eng->bus().messages_for_session(r.beta).empty());
    CHECK(r.eng->bus().messages_for_session(r.gamma).empty());
    // The hook ends on it and comes back; the AI too: the message is taken then.
    r.runner->end_hook(r.runner->generation_of("beta"));
    r.tick();
    CHECK(r.runner->generation_of("beta") == 0);  // not at once: 1 s, as v1
    CHECK(r.eng->bus().set_duty("beta", bus::Duty::On).ok);
    r.tick(1000);
    CHECK(r.runner->generation_of("beta") != 0);
    const auto again = r.runner->deliver("beta", "1796003830024-0", "walnut", "hello", "off duty");
    r.tick();
    r.tick();
    CHECK(r.runner->answer_to(again) != nullptr && r.runner->answer_to(again)->take);
    CHECK(r.said(r.beta, "off duty"));
}

void beside_another_server() {
    Rig r("beside");
    // v1's hook holds beta's inbox: nova-bus says so, delivers nothing, and ends. v2 waits and asks again.
    r.runner->line("beta", "HOOK WAIT name=beta held_since=1 ttl=30s budget=40s");
    r.tick();
    CHECK(r.runner->live.size() == 2);  // one hook for the inbox, never a second beside it
    const auto first = r.runner->generation_of("beta");
    r.runner->end_hook(first);
    r.tick();
    CHECK(r.runner->generation_of("beta") == 0);
    r.tick(1000);
    CHECK(r.runner->generation_of("beta") == 0);
    r.tick(1000);
    CHECK(r.runner->generation_of("beta") > first);
    CHECK(r.snap(r.beta).open_turn == 0);
    // v1 is gone: the hook claims the name and v2 takes its mail.
    r.runner->line("beta", "HOOK OK name=beta waiting=1");
    (void)r.runner->deliver("beta", "1796003830024-0", "walnut", "hello", "after the hand-over");
    r.tick();
    r.tick();
    CHECK(r.said(r.beta, "after the hand-over"));
}

void prefixed_names_need_the_mark() {
    Rig r("mark", engine::OutsideNames::Prefixed);
    CHECK(!r.runner->started.empty());
    if (r.runner->started.empty()) return;
    const auto& a = r.runner->started.front().command.args;
    CHECK(a.size() > 3 && a[2] == "nexus/beta" && a[3] == "--nexus-server");
}

void prefixed_names_wait_for_the_mark() {
    Rig r("nomark", engine::OutsideNames::Prefixed, "the made-up mark is missing");
    for (int i = 0; i < 4; ++i) r.tick(3000);
    CHECK(r.runner->started.empty());  // without the server's mark no inbox is hooked by a prefixed name
    r.runner->mark.clear();
    for (int i = 0; i < 2; ++i) r.tick(3000);
    CHECK(r.runner->live.size() == 2);
}

void an_old_nova_bus_is_not_tried_again() {
    Rig r("old", engine::OutsideNames::Prefixed);
    r.runner->line("beta", "nova-bus hook: unknown flag --nexus-server; run: nova-bus hook -h");
    r.runner->end_hook(r.runner->generation_of("beta"));
    for (int i = 0; i < 5; ++i) r.tick(31000);
    CHECK(r.runner->generation_of("beta") == 0);  // never a silent retry
    r.runner->signature = "2";                    // nova-bus was replaced
    for (int i = 0; i < 2; ++i) r.tick(3000);
    CHECK(r.runner->generation_of("beta") != 0);
}

void what_cannot_be_delivered_is_told() {
    Rig r("kept");
    // A secret in it: kept, and its recipient told who sent it, how long it was and why, in none of the sender's words.
    const auto n = r.runner->deliver("beta", "1796003830024-0", "walnut", "a log", "access_token=tok_live_1234567890abcdef");
    for (int i = 0; i < 3; ++i) r.tick();
    CHECK(r.runner->kept_refused.size() == 1 && r.runner->kept.empty());
    CHECK(r.runner->answer_to(n) != nullptr && r.runner->answer_to(n)->take);
    CHECK(r.said(r.beta, "nexus did not give you a message from walnut on the message bus"));
    CHECK(!r.said(r.beta, "a log") && r.said(r.beta, "It was 38 bytes"));
    CHECK(!r.said(r.beta, "tok_live"));
    const auto told = r.eng->bus().messages_for_session(r.beta).size();
    const auto again = r.runner->deliver("beta", "1796003830024-0", "walnut", "a log", "access_token=tok_live_1234567890abcdef");
    for (int i = 0; i < 3; ++i) r.tick();
    CHECK(r.runner->answer_to(again) != nullptr && r.runner->answer_to(again)->take);
    CHECK(r.eng->bus().messages_for_session(r.beta).size() == told);  // told once
    // One that could not be kept stays outside, and no one is told it was.
    r.runner->keeps = false;
    const auto m = r.runner->deliver("gamma", "1796003830025-0", "walnut", "a log", "access_token=tok_live_1234567890abcdef");
    for (int i = 0; i < 3; ++i) r.tick();
    CHECK(r.runner->answer_to(m) != nullptr && r.runner->answer_to(m)->take == false);
    CHECK(r.eng->bus().messages_for_session(r.gamma).empty());
}

void a_strangers_that_cannot_be_kept_stays() {
    Rig r("unkept");
    r.runner->keeps = false;
    const auto n = r.runner->deliver("beta", "1796003830024-0", "stranger", "hello", "let me in");
    for (int i = 0; i < 3; ++i) r.tick();
    CHECK(r.runner->answer_to(n) != nullptr && r.runner->answer_to(n)->take == false);
    // It is a refusal, with a refusal's backoff: 1 s, then 2 s; not the flat 2 s of a hook that ended by itself.
    r.runner->end_hook(r.runner->generation_of("beta"));
    r.tick();
    r.tick(1000);
    CHECK(r.runner->generation_of("beta") != 0);
    (void)r.runner->deliver("beta", "1796003830024-0", "stranger", "hello", "let me in");
    for (int i = 0; i < 3; ++i) r.tick();
    r.runner->end_hook(r.runner->generation_of("beta"));
    r.tick();
    r.tick(1500);
    CHECK(r.runner->generation_of("beta") == 0);
    r.tick(1000);
    CHECK(r.runner->generation_of("beta") != 0);
}

void a_long_text_is_a_file_of_the_ais() {
    Rig r("long");
    const auto n = r.runner->deliver("beta", "1796003830024-0", "walnut", "a book", "", 300u << 20);
    for (int i = 0; i < 4; ++i) r.tick();
    CHECK(r.runner->placed_in == r.dir.string());
    CHECK(r.runner->answer_to(n) != nullptr && r.runner->answer_to(n)->take);
    CHECK(r.said(r.beta, "it is in the file incoming/bus-made-up/message.txt (314572800 bytes)"));
    // A subject the outside bus takes and this one does not: on one line, or said to be none.
    (void)r.runner->deliver("gamma", "1796003830026-0", "walnut", "two\nlines\there", "first");
    for (int i = 0; i < 3; ++i) r.tick();
    CHECK(r.said(r.gamma, "Subject: two lines here"));
}

// At most one from outside waits here for an AI; an AI that cannot take mail has none taken for it.
void mail_waits_on_the_outside_bus() {
    Rig r("waits");
    // beta is in a turn and takes nothing into it: the first message waits for its next turn.
    CHECK(r.eng->drivers().submit_prompt(std::to_string(r.beta), "the person's work", nullptr, false, r.clock.now_ms()).is_ok());
    std::vector<std::uint64_t> n;
    for (int i = 0; i < 5; ++i) {
        n.push_back(r.runner->deliver("beta", "179600383003" + std::to_string(i) + "-0", "walnut", "m", "text"));
        r.tick();
        r.tick();
    }
    std::size_t taken = 0, waiting = 0;
    for (const auto number : n) {
        if (r.runner->answer_to(number) != nullptr && r.runner->answer_to(number)->take) ++taken;
    }
    for (const auto& m : r.eng->bus().messages_for_session(r.beta)) {
        if (m.stage == bus::MessageStage::Held || m.stage == bus::MessageStage::Queued) ++waiting;
    }
    CHECK(waiting <= 1);
    CHECK(waiting == 0 || taken == 1);
    // Out of credits.
    auto& g = r.eng->drivers();
    std::uint64_t turn = 0;
    CHECK(g.submit_prompt(std::to_string(r.gamma), "work", &turn, false, r.clock.now_ms()).is_ok());
    drivers::proto::Error limit;
    limit.turn = turn;
    limit.code = drivers::proto::ErrorCode::UsageLimit;
    limit.resets_at = r.clock.now_ms() / 1000 + 3600;
    r.host.enqueue_stdout_all(drivers::proto::encode_driver_message(limit));
    (void)g.poll_session(std::to_string(r.gamma), 0, r.clock.now_ms());
    CHECK(r.snap(r.gamma).credits.out());
    const auto out = r.runner->deliver("gamma", "1796003830050-0", "walnut", "m", "text");
    for (int i = 0; i < 3; ++i) r.tick();
    CHECK(r.runner->answer_to(out) != nullptr && r.runner->answer_to(out)->take == false);
    CHECK(r.eng->bus().messages_for_session(r.gamma).empty());
}

void a_registry_that_fails_takes_nothing() {
    Rig r("registry");
    r.runner->roster = "not a roster";
    r.tick(31000);
    r.tick();
    CHECK(r.runner->live.empty() && r.runner->released.size() == 2);  // as v1: no address, no hook
    CHECK(r.send("beta", "walnut", "x") ==
          "Not sent to walnut: temporary message bus lookup failure for beta (Cannot read the message bus roster from the "
          "registry: not_a_roster). Send it again shortly.");
    r.runner->roster = kRoster;
    for (int i = 0; i < 3; ++i) r.tick(6000);
    CHECK(r.runner->live.size() == 2);
}

void hooks_only_its_own_ais() {
    // A roster of two, one of whom works on another machine, and a session left by an AI no longer on it.
    const auto dir = std::filesystem::current_path() / "outside_bus_roster_file";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir / "nexus-config", ec);
    {
        std::ofstream(dir / "nexus-config" / "accounts.json")
            << R"({"version":3,"owner":"pat","workspace_org":"robotgamedevelopers",)"
               R"("accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})";
        std::ofstream(dir / "nexus-config" / "ais.json")
            << R"({"version":2,"ais":[{"name":"ada","accounts":["fixture"],"admin":true},)"
               R"({"name":"bo","accounts":["fixture"],"admin":false,)"
               R"("instances":[{"name":"far","machine":"far-machine","dir":"/made/up/bo"}]}]})";
    }
    bus::ManualClock clock;
    drivers::MockProcessHost host;
    auto runner = std::make_shared<FakeRunner>();
    runner->roster = "nexus-bus-roster-v1\n";
    for (const char* name : {"ada", "bo", "gone"}) {
        runner->roster += std::string(name) + "\tmock\t127.0.0.1:6400\tsandbox\n";
    }
    engine::EngineConfig cfg;
    cfg.state_dir = dir.string();
    cfg.machine_name = "here-machine";
    cfg.clock_override = &clock;
    cfg.driver_process_host_override = &host;
    cfg.async_jobs_manual_executor = true;
    cfg.outside_bus = engine::OutsideNames::Bare;
    cfg.outside_runner_override = runner;
    {
        engine::UnifiedServerEngine eng(cfg);
        const auto opened = eng.open();
        if (!opened.ok()) std::fprintf(stderr, "open: %s\n", opened.what.c_str());
        CHECK(opened.ok());
        int n = 900;
        for (const char* name : {"ada", "bo", "gone"}) {
            drivers::SessionConfig sc;
            sc.session_id = std::to_string(++n);
            sc.ai_name = name;
            sc.harness = drivers::Harness::Mock;
            sc.binary = "/bin/mock";
            sc.project_dir = dir.string();
            CHECK(eng.drivers().create_or_update_session(sc).is_ok());
        }
        for (int i = 0; i < 4; ++i) {
            clock.advance(3000);
            (void)eng.tick_bus();
            (void)eng.drain_async_completions();
        }
        CHECK(runner->live.size() == 1 && runner->generation_of("ada") != 0);
        CHECK(eng.outside_names("ada") == (std::set<std::string>{"bo", "gone"}));
    }
    std::filesystem::remove_all(dir, ec);
}

void outside_names() {
    Rig r("names");
    CHECK(r.eng->outside_names("beta") == std::set<std::string>{"walnut"});  // never this server's own
    CHECK(r.eng->outside_names("nobody").empty());
    CHECK(r.eng->bus().who_for("beta", "", {}, {}).find("walnut\toutside nexus") != std::string::npos);
}

void close_releases() {
    Rig r("close");
    CHECK(r.runner->live.size() == 2);
    r.eng->close();
    CHECK(r.runner->released.size() == 2);
    CHECK(r.runner->live.empty() && r.runner->killed.empty());
    // A hook that does not end is not waited for: core gives the whole hand-over 1 s.
    Rig deaf("close_deaf");
    deaf.runner->deaf = true;
    CHECK(deaf.send("beta", "walnut", "still going").empty());
    deaf.tick();
    const auto from = std::chrono::steady_clock::now();
    deaf.eng->close();
    CHECK(std::chrono::steady_clock::now() - from < std::chrono::milliseconds(1000));
    CHECK(deaf.runner->released.size() == 2 && deaf.runner->live.size() == 2);
}

void unfinished_send_is_told() {
    // The server ends between a send's mark and its answer: the next one tells its sender, and never sends it again.
    Rig r("unfinished");
    CHECK(r.send("beta", "walnut", "in the middle").empty());
    r.tick();
    CHECK(r.runner->sends.size() == 1);
    r.eng->close();
    r.runner->events.clear();
    r.runner->live.clear();
    r.eng = std::make_unique<engine::UnifiedServerEngine>(r.cfg);
    CHECK(r.eng->open(true).ok());
    for (int i = 0; i < 4; ++i) r.tick(3000);
    CHECK(r.runner->sends.size() == 1);
    bool told = false;
    for (const auto& m : r.eng->bus().messages_for_session(r.beta)) {
        told = told || m.body.find("may or may not have reached walnut") != std::string::npos;
    }
    CHECK(told);
}

}  // namespace

// What a person starts the server with cannot turn it on while outside-bus-blocked-inbox is open.
void turning_it_on_is_refused_by_name() {
    using engine::OutsideNames;
    using engine::outside_names_setting;
    for (const char* word : {"bare", "prefixed"}) {
        OutsideNames names = OutsideNames::Bare;
        const std::string why = outside_names_setting(word, names);
        CHECK(names == OutsideNames::Off && why.find("outside-bus-blocked-inbox") != std::string::npos);
    }
    OutsideNames names = OutsideNames::Bare;
    CHECK(outside_names_setting("off", names).empty() && names == OutsideNames::Off);
    CHECK(outside_names_setting("on", names) == "takes off, bare or prefixed" && names == OutsideNames::Off);
}

int main() {
    turning_it_on_is_refused_by_name();
    opens_a_turn();
    sends_out();
    refusals();
    off_is_nothing();
    filters_who_is_no_ai();
    waits_for_the_roster();
    stays_outside_while_away();
    beside_another_server();
    prefixed_names_need_the_mark();
    prefixed_names_wait_for_the_mark();
    an_old_nova_bus_is_not_tried_again();
    what_cannot_be_delivered_is_told();
    a_strangers_that_cannot_be_kept_stays();
    a_long_text_is_a_file_of_the_ais();
    mail_waits_on_the_outside_bus();
    a_registry_that_fails_takes_nothing();
    hooks_only_its_own_ais();
    outside_names();
    close_releases();
    unfinished_send_is_told();
    std::printf("app_engine_outside_bus_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
