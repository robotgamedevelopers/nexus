// A Nexus AI's send to an AI outside Nexus, sent on the message bus by the server (src/server/bus_relay.h,
// models/BusRelay.tla, docs/accounts.md "AIs outside Nexus"): the words nova-bus is run with, with the bare names and
// the prefixed ones; one send per nonce, its answer once nova-bus has finished; the refusals; and what an answer says.
//
// In memory only: nova-bus is a fake runner that records its words and input, and a send runs when the test says
// (the spawn holds it). No process, socket, file or clock.
//
//   bus_relay_test           runs every group
//   bus_relay_test <group>   runs one: words answers refusals outcome names

#include <cstdio>
#include <cstring>
#include <deque>
#include <future>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "server/bus_relay.h"
#include "sync/bus_peer.h"

namespace {

using namespace nexus;
using namespace nexus::server;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

bool contains(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

std::string joined(const Command& c) {
    std::string out = c.program;
    for (const auto& a : c.arguments) out += " " + a;
    return out;
}

const std::string kNonce(32, 'a');
const std::string kEnv = "/usr/bin/env -i HOME=/home/r PATH=/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin "
                         "NOVA_BUS_REDIS=127.0.0.1:6380 NOVA_BUS_USER=bus";
const std::string kNovaBus = "/home/r/.local/bin/nova-secrets exec --only NOVA_BUS_PASSWORD -- /home/r/.local/bin/nova-bus";

sync::BusRelayAsk mail(std::string replyTo = {}) { return {"ada", "outside", "Review", "Please check.\nTwo lines.", std::move(replyTo)}; }

CommandResult exited(int code, std::string out = {}, std::string err = {}) {
    CommandResult r;
    r.end = CommandResult::End::Exited;
    r.code = code;
    r.out = std::move(out);
    r.err = std::move(err);
    return r;
}

// The fake nova-bus: each run's words and input, and what the next run returns. A send runs when the test runs it.
struct Bus {
    std::vector<std::pair<std::string, std::string>> runs;
    std::vector<int> deadlines;
    CommandResult next = exited(0, "outside 1730800000000-7\n");
    std::deque<std::packaged_task<CommandResult()>> held;

    BusRelay::Runner runner() {
        return [this](const Command& c, int deadline, std::string_view input) {
            runs.push_back({joined(c), std::string(input)});
            deadlines.push_back(deadline);
            return next;
        };
    }
    BusRelay::Spawn spawn() {
        return [this](std::function<CommandResult()> job) {
            std::packaged_task<CommandResult()> task(std::move(job));
            auto result = task.get_future();
            held.push_back(std::move(task));
            return result;
        };
    }
    void runAll() {
        while (!held.empty()) {
            auto task = std::move(held.front());
            held.pop_front();
            task();
        }
    }
};

// The store's notes of the sends made, which outlive an image.
struct Notes {
    std::map<std::string, bool> noted;
    bool fail = false;
    BusRelay::Notes of(const std::string& nonce) {
        return {[this, nonce] { return noted.contains(nonce); },
                [this, nonce] {
                    if (fail) return false;
                    noted[nonce] = true;
                    return true;
                }};
    }
};

void testWords() {
    Bus bus;
    BusRelay relay("/home/r", bus.runner(), bus.spawn());
    relay.setRoutes({}, false, {{"ada", "127.0.0.1:6380"}});
    // With the bare names: as the AI's own name, through nova-secrets, with the hook's environment and nothing else.
    CHECK(joined(relay.command("127.0.0.1:6380", mail())) ==
          kEnv + " " + kNovaBus + " send --as ada --to outside -- Review -");
    CHECK(joined(relay.command("127.0.0.1:6380", mail("1730800000000-0"))) ==
          kEnv + " " + kNovaBus + " send --as ada --to outside --re 1730800000000-0 -- Review -");
    // With the config's bus launcher in place of nova-secrets and nova-bus.
    relay.setRoutes("/opt/bus/launch", false, {{"ada", "127.0.0.1:6380"}});
    CHECK(joined(relay.command("127.0.0.1:6380", mail())) == kEnv + " /opt/bus/launch send --as ada --to outside -- Review -");
    // With the prefixed names: as nexus/ada, which nova-bus takes only from the Nexus server (--nexus-server).
    relay.setRoutes({}, true, {{"ada", "127.0.0.1:6380"}});
    CHECK(joined(relay.command("127.0.0.1:6380", mail("1730800000000-0"))) ==
          kEnv + " " + kNovaBus + " send --as nexus/ada --nexus-server --to outside --re 1730800000000-0 -- Review -");
    // Run for real: the words, the body on its input, nova-bus's deadline inside the driver's 30 s.
    Notes notes;
    relay.ask(1, 100, kNonce, mail(), notes.of(kNonce));
    bus.runAll();
    CHECK(bus.runs.size() == 1);
    CHECK(!bus.runs.empty() && bus.runs[0].first == kEnv + " " + kNovaBus + " send --as nexus/ada --nexus-server --to outside -- Review -");
    CHECK(!bus.runs.empty() && bus.runs[0].second == "Please check.\nTwo lines.\n");
    CHECK(!bus.deadlines.empty() && bus.deadlines[0] == BusRelay::kDeadlineSeconds && BusRelay::kDeadlineSeconds < 30);
    const auto answers = relay.answers();
    CHECK(answers.size() == 1 && answers[0].receipt == "Sent to outside on the message bus as nexus/ada (id 1730800000000-7).");
}

void testAnswers() {
    Bus bus;
    Notes notes;
    BusRelay relay("/home/r", bus.runner(), bus.spawn());
    relay.setRoutes({}, false, {{"ada", "127.0.0.1:6380"}});
    CHECK(relay.idle() && !relay.knows(1, kNonce));
    relay.ask(1, 100, kNonce, mail(), notes.of(kNonce));
    // Noted in the store before it is sent, then one send started; no answer until it ends.
    CHECK(notes.noted.contains(kNonce) && bus.held.size() == 1 && bus.runs.empty());
    CHECK(relay.knows(1, kNonce) && relay.running() && !relay.idle());
    CHECK(relay.answers().empty());
    // Read again while it runs (a driver's retry with the same nonce, here from a new driver): no second send, and the
    // answer goes to the driver that asked last.
    relay.ask(1, 101, kNonce, mail(), notes.of(kNonce));
    CHECK(bus.held.size() == 1 && relay.answers().empty());
    bus.runAll();
    CHECK(bus.runs.size() == 1);
    auto answers = relay.answers();
    CHECK(answers.size() == 1);
    if (!answers.empty()) {
        CHECK(answers[0].session == 1 && answers[0].pid == 101 && answers[0].nonce == kNonce && answers[0].why.empty());
        CHECK(answers[0].receipt == "Sent to outside on the message bus as ada (id 1730800000000-7).");
    }
    CHECK(relay.idle() && !relay.running());
    // Read again once answered: the same answer again, never a second send.
    relay.ask(1, 101, kNonce, mail(), notes.of(kNonce));
    CHECK(bus.held.empty() && bus.runs.size() == 1);
    answers = relay.answers();
    CHECK(answers.size() == 1 && !answers.empty() && answers[0].receipt == "Sent to outside on the message bus as ada (id 1730800000000-7).");
    // Another nonce is another send.
    const std::string other(32, 'b');
    relay.ask(1, 101, other, mail(), notes.of(other));
    bus.runAll();
    CHECK(bus.runs.size() == 2 && relay.answers().size() == 1);
    // A later image (a swap since) knows only the store's note: the nonce is not sent again.
    BusRelay later("/home/r", bus.runner(), bus.spawn());
    later.setRoutes({}, false, {{"ada", "127.0.0.1:6380"}});
    later.ask(1, 101, kNonce, mail(), notes.of(kNonce));
    CHECK(bus.held.empty() && bus.runs.size() == 2);
    answers = later.answers();
    CHECK(answers.size() == 1 && !answers.empty() && answers[0].receipt.empty() &&
          contains(answers[0].why, "Not sent again"));
}

void testRefusals() {
    Notes notes;
    // A server that cannot run nova-bus: refused at once, nothing noted.
    {
        BusRelay relay("/home/r");
        relay.setRoutes({}, false, {{"ada", "127.0.0.1:6380"}});
        relay.ask(1, 100, kNonce, mail(), notes.of(kNonce));
        const auto answers = relay.answers();
        CHECK(answers.size() == 1 && !answers.empty() && contains(answers[0].why, "cannot send on the message bus"));
        CHECK(notes.noted.empty() && relay.idle());
    }
    // An AI with no inbox on this server: nova-bus sends only as a name its hook holds.
    Bus bus;
    {
        BusRelay relay("/home/r", bus.runner(), bus.spawn());
        relay.setRoutes({}, false, {{"bo", "127.0.0.1:6380"}});
        relay.ask(1, 100, kNonce, mail(), notes.of(kNonce));
        const auto answers = relay.answers();
        CHECK(answers.size() == 1 && !answers.empty() &&
              contains(answers[0].why, "ada has no message bus inbox on this nexus server"));
        CHECK(bus.held.empty() && notes.noted.empty());
        // Asked again: the same refusal, still nothing sent.
        relay.ask(1, 100, kNonce, mail(), notes.of(kNonce));
        CHECK(relay.answers().size() == 1 && bus.held.empty());
    }
    // A transient bus-roster lookup failure must say so rather than blaming missing nova-config inbox configuration.
    {
        BusRelay relay("/home/r", bus.runner(), bus.spawn());
        relay.setRoutes({}, false, {{"bo", "127.0.0.1:6380"}},
                        {{"ada", "Cannot read the message bus roster."}});
        relay.ask(1, 100, kNonce, mail(), notes.of(kNonce));
        const auto answers = relay.answers();
        CHECK(answers.size() == 1 && !answers.empty() &&
              contains(answers[0].why, "temporary message bus lookup failure for ada") &&
              contains(answers[0].why, "Cannot read the message bus roster.") &&
              contains(answers[0].why, "Send it again shortly.") &&
              !contains(answers[0].why, "has no message bus inbox") &&
              !contains(answers[0].why, "nova-config row"));
        CHECK(bus.held.empty() && notes.noted.empty());
    }
    // The store does not take the note: not sent, since a later image could not tell it was.
    {
        notes.fail = true;
        BusRelay relay("/home/r", bus.runner(), bus.spawn());
        relay.setRoutes({}, false, {{"ada", "127.0.0.1:6380"}});
        relay.ask(1, 100, kNonce, mail(), notes.of(kNonce));
        const auto answers = relay.answers();
        CHECK(answers.size() == 1 && !answers.empty() && contains(answers[0].why, "could not record the send"));
        CHECK(bus.held.empty());
        notes.fail = false;
    }
    // A refused or failed send is told, and the same message sent again (a new nonce) goes.
    {
        BusRelay relay("/home/r", bus.runner(), bus.spawn());
        relay.setRoutes({}, false, {{"ada", "127.0.0.1:6380"}});
        bus.next = exited(1, {}, "noise\nSEND FAILED to=outside: no such recipient\n");
        relay.ask(1, 100, kNonce, mail(), notes.of(kNonce));
        bus.runAll();
        auto answers = relay.answers();
        CHECK(answers.size() == 1 && !answers.empty() && answers[0].receipt.empty() &&
              answers[0].why == "Not sent to outside: SEND FAILED to=outside: no such recipient. Send it again once that "
                                "is put right.");
        bus.next = exited(0, "outside 1730800000000-8\n");
        const std::string again(32, 'c');
        relay.ask(1, 100, again, mail(), notes.of(again));
        bus.runAll();
        answers = relay.answers();
        CHECK(answers.size() == 1 && !answers.empty() && contains(answers[0].receipt, "(id 1730800000000-8)"));
    }
}

void testOutcome() {
    BusRelay relay("/home/r");
    const auto why = [&](const CommandResult& r) { return relay.outcome(mail(), r).why; };
    // Taken: the receipt, with nova-bus's id when it printed one.
    CHECK(relay.outcome(mail(), exited(0, "outside 1730800000000-7\n")).receipt ==
          "Sent to outside on the message bus as ada (id 1730800000000-7).");
    CHECK(relay.outcome(mail(), exited(0, "something else\n")).receipt == "Sent to outside on the message bus as ada.");
    CHECK(relay.outcome(mail(), exited(0, "outside 1730800000000-7\n")).why.empty());
    // Not taken: nova-bus's own first line, and nothing else it printed.
    CHECK(why(exited(1, "", "token=hunter2\nnova-bus send: outside is not hooked in\nmore\n")) ==
          "Not sent to outside: nova-bus send: outside is not hooked in. Send it again once that is put right.");
    CHECK(why(exited(3, "", "nothing it names\n")) ==
          "Not sent to outside: nova-bus send exited 3. Send it again once that is put right.");
    CHECK(!contains(why(exited(1, "", "token=hunter2\n")), "hunter2"));
    CHECK(contains(why(exited(127)), "could not run nova-secrets and nova-bus"));
    CommandResult missing;
    missing.end = CommandResult::End::NotFound;
    CHECK(contains(why(missing), "could not run nova-secrets and nova-bus"));
    // An older nova-bus, with the prefixed names: the version they need.
    CHECK(contains(why(exited(2, "", "nova-bus send: unknown flag --nexus-server; run: nova-bus send -h\n")),
                   "nova-bus here does not take --nexus-server, which the prefixed bus names need (nova-tools after "
                   "v2.0.93 and nova-sprint after v2.0.64)"));
    // Past its deadline, or stopped: it may have reached them, so it is not said to have failed.
    CommandResult late;
    late.end = CommandResult::End::TimedOut;
    CHECK(contains(why(late), "Not confirmed") && contains(why(late), "Ask outside before sending it again"));
    CHECK(relay.outcome(mail(), late).receipt.empty());
}

void testNames() {
    CHECK(sync::outsideBusName("rowan", false) == "rowan");
    CHECK(sync::outsideBusName("rowan", true) == "nexus/rowan");  // behaviour: nexus-ai-prefixed-outside-the-bus
    CHECK((sync::outsideBusAs("rowan", false) == std::vector<std::string>{"--as", "rowan"}));
    CHECK((sync::outsideBusAs("rowan", true) == std::vector<std::string>{"--as", "nexus/rowan", "--nexus-server"}));
    CHECK(sync::novaBusTooOld("nova-bus hook: unknown flag --nexus-server; run: nova-bus hook -h"));
    CHECK(sync::novaBusTooOld("nova-bus send: unknown flag --nexus-server; run: nova-bus send -h"));
    CHECK(!sync::novaBusTooOld("nova-bus hook: unknown flag --exec; run: nova-bus hook -h"));
    CHECK(!sync::novaBusTooOld("nova-bus hook: --nexus-server refused: only the nexus server holds it"));
    // A sender's envelope may name '/', which the inbox refuses, and may be longer than an AI's name (a service's
    // hook); a recipient's name never holds '/'.
    CHECK(sync::busEnvelopeSender("nexus/rowan") && sync::busEnvelopeSender("sprint"));
    CHECK(sync::busEnvelopeSender(std::string(141, 'a')));
    CHECK(!sync::busEnvelopeSender("") && !sync::busEnvelopeSender("a b") && !sync::busEnvelopeSender("a\tb"));
    CHECK(!sync::busPeerName("nexus/rowan") && sync::busPeerName("rowan"));  // behaviour: real-bus-name-never-holds-slash
}

} // namespace

int main(int argc, char** argv) {
    struct Group {
        const char* name;
        void (*run)();
    };
    const Group groups[] = {{"words", testWords}, {"answers", testAnswers}, {"refusals", testRefusals},
                            {"outcome", testOutcome}, {"names", testNames}};
    bool ran = false;
    for (const Group& g : groups) {
        if (argc > 1 && std::strcmp(argv[1], g.name) != 0) continue;
        g.run();
        ran = true;
    }
    if (!ran) {
        std::fprintf(stderr, "bus_relay_test: no group %s\n", argc > 1 ? argv[1] : "");
        return 2;
    }
    if (failures != 0) {
        std::fprintf(stderr, "bus_relay_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("bus_relay_test: ok\n");
    return 0;
}
