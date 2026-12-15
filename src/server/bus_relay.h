// A Nexus AI's native send to an AI outside Nexus (sync::Hub::sendBus's relay), sent on the message bus by the
// server as that AI: one `nova-bus send` per nonce, through the nova-secrets and nova-bus programs (or the config's
// bus launcher) and the Redis address its inbox's hook uses (server/bus_listener.h), with the hook's environment, off
// the serving loop. The bus password reaches only nova-bus, never a driver (docs/accounts.md, "AIs outside Nexus").
//
// A nonce is sent at most once: a nonce already relaying waits on that relay, and one already answered is answered
// the same again (models/BusRelay.tla NeverTwice). The answer is a receipt only once nova-bus has taken the message,
// and otherwise says it was not sent, or that it may have been (NoFalseReceipt). Every ask is answered while its
// driver lives (NeverLost): a swap waits until no relay runs and no answer waits to be told (idle()).
#pragma once

#include "command.h"
#include "sync/hub.h"

#include <cstddef>
#include <deque>
#include <functional>
#include <future>
#include <map>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <vector>

namespace nexus::server {

class BusRelay {
public:
    // Runs one command with its deadline in seconds and its standard input: runCommandWithInput, or a test's fake.
    using Runner = std::function<nexus::CommandResult(const nexus::Command&, int, std::string_view)>;
    // Starts a job off the serving loop: std::async when empty, or a walk's, which runs it when the walk says.
    using Spawn = std::function<std::future<nexus::CommandResult>(std::function<nexus::CommandResult()>)>;
    struct Answer {
        sync::SessionId session = 0;
        pid_t pid = -1;
        std::string nonce, receipt, why;
    };
    // nova-bus send's deadline: inside the 30 s a driver waits for its answer (drivers/claude/src/driver.ts sendMail).
    static constexpr int kDeadlineSeconds = 15;
    // The answered relays kept, so a nonce asked again is answered again rather than sent again.
    static constexpr std::size_t kKeptAnswers = 1024;

    // Without a runner every relay is refused: this server cannot send on the message bus.
    explicit BusRelay(std::string home = {}, Runner run = {}, Spawn spawn = {});
    BusRelay(const BusRelay&) = delete;
    BusRelay& operator=(const BusRelay&) = delete;
    ~BusRelay();

    // The config's bus launcher (server/home.h; empty: the installed nova-secrets and nova-bus), its bus-names (true:
    // prefixed, nexus/<name>), and each inbox this server hooks with its Redis address (BusInbox::inboxes): a send
    // goes as its AI, by the name its inbox's hook holds, from that inbox's address.
    void setRoutes(std::string launcher, bool prefixed, std::map<std::string, std::string> inboxes,
                   std::map<std::string, std::string> lookupProblems = {});
    // The store's note of a relay (sync::Hub::busRelayNoted, noteBusRelay): whether the nonce was ever sent, and the
    // note, written before it is (false when the store did not take it).
    struct Notes {
        std::function<bool()> noted;
        std::function<bool()> note;
    };
    // A driver's send to an AI outside Nexus (models/BusRelay.tla Ask, Again): started, unless its nonce is relaying
    // (then it waits on that relay), answered (then it is answered the same again), or noted by an image before this
    // one (then it is answered that it was sent once and is not sent again). Refused at once, with why, for an AI
    // with no inbox on this server: nova-bus sends only as a name its hook holds.
    void ask(sync::SessionId session, pid_t pid, const std::string& nonce, const sync::BusRelayAsk& mail,
             const Notes& notes);
    // Whether this image knows the nonce: relaying, or answered.
    bool knows(sync::SessionId session, const std::string& nonce) const;
    // The walk's faulty runs alone (tests/server/bus_relay_walk.cpp): a nonce asked again is sent again (rerun), or a
    // send is answered as sent as soon as it starts (early).
    void injectRerunFault() { rerunFault_ = true; }
    void injectEarlyFault() { earlyFault_ = true; }
    // The answers to tell since the last call: each relay that ended (Finish), and each refusal or repeat.
    std::vector<Answer> answers();
    // No relay running and no answer waiting: a swap point (Drivers::swappable).
    bool idle() const;
    // Whether a relay runs: the serving loop looks again soon, since a running relay has no descriptor to poll.
    bool running() const { return !running_.empty(); }
    // The command a send runs, for the tests: `env -i` with the hook's environment, the launcher, then `send`.
    nexus::Command command(const std::string& address, const sync::BusRelayAsk& mail) const;
    // What a finished send tells its AI: the receipt, or why it was not sent (or may have been).
    Answer outcome(const sync::BusRelayAsk& mail, const nexus::CommandResult& result) const;

private:
    struct Running {
        sync::SessionId session = 0;
        pid_t pid = -1;
        std::string nonce;
        sync::BusRelayAsk mail;
        std::future<nexus::CommandResult> result;
    };
    std::string home_, launcher_;
    bool prefixed_ = false;
    Runner run_;
    Spawn spawn_;
    std::map<std::string, std::string> inboxes_;
    std::map<std::string, std::string> lookupProblems_;
    std::map<std::string, Running> running_;     // by key: session and nonce
    std::map<std::string, Answer> answered_;     // by key, the last kKeptAnswers
    std::deque<std::string> answeredOrder_;
    std::vector<Answer> untold_;
    bool rerunFault_ = false, earlyFault_ = false;
    unsigned reruns_ = 0;
    void keep(const std::string& key, const Answer& a);
};

} // namespace nexus::server
