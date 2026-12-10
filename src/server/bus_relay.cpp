#include "server/bus_relay.h"

#include "sync/bus_peer.h"

#include <chrono>
#include <system_error>
#include <utility>

namespace nexus::server {

using namespace std::chrono_literals;

namespace {

using End = nexus::CommandResult::End;

std::string keyOf(sync::SessionId session, const std::string& nonce) { return std::to_string(session) + ":" + nonce; }

// nova-bus's own words for why a send was refused (its first line that names nova-bus, nova-secrets or SEND FAILED),
// one printable line of at most 300 bytes; empty when it printed none. Nothing else it printed is passed on.
std::string ownWords(const std::string& err) {
    std::size_t at = 0;
    while (at < err.size()) {
        auto end = err.find('\n', at);
        if (end == std::string::npos) end = err.size();
        std::string line = err.substr(at, end - at);
        at = end + 1;
        if (!line.starts_with("nova-bus") && !line.starts_with("nova-secrets") && !line.starts_with("SEND FAILED"))
            continue;
        for (char& c : line)
            if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) c = ' ';
        if (line.size() > 300) line = line.substr(0, 300);
        while (!line.empty() && line.back() == ' ') line.pop_back();
        return line;
    }
    return {};
}

} // namespace

BusRelay::BusRelay(std::string home, Runner run, Spawn spawn)
    : home_(std::move(home)), run_(std::move(run)), spawn_(std::move(spawn)) {}

// A relay still running when the server ends is waited for (its future's own end), never cut while nova-bus sends.
BusRelay::~BusRelay() = default;

void BusRelay::setRoutes(std::string launcher, bool prefixed, std::map<std::string, std::string> inboxes,
                         std::map<std::string, std::string> lookupProblems) {
    launcher_ = std::move(launcher);
    prefixed_ = prefixed;
    inboxes_ = std::move(inboxes);
    lookupProblems_ = std::move(lookupProblems);
}

nexus::Command BusRelay::command(const std::string& address, const sync::BusRelayAsk& mail) const {
    // The hook's environment and nothing of the server's (server/bus_listener.cpp): nova-secrets adds the password for
    // nova-bus alone.
    nexus::Command c{"/usr/bin/env",
                     {"-i", "HOME=" + home_, "PATH=/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin",
                      "NOVA_BUS_REDIS=" + address, "NOVA_BUS_USER=bus"},
                     "nova-bus send"};
    if (launcher_.empty())
        c.arguments.insert(c.arguments.end(), {home_ + "/.local/bin/nova-secrets", "exec", "--only",
                                               "NOVA_BUS_PASSWORD", "--", home_ + "/.local/bin/nova-bus"});
    else
        c.arguments.push_back(launcher_);
    c.arguments.push_back("send");
    const auto as = sync::outsideBusAs(mail.ai, prefixed_);
    c.arguments.insert(c.arguments.end(), as.begin(), as.end());
    c.arguments.insert(c.arguments.end(), {"--to", mail.to});
    if (!mail.replyTo.empty()) c.arguments.insert(c.arguments.end(), {"--re", mail.replyTo});
    c.arguments.insert(c.arguments.end(), {"--", mail.subject, "-"});
    return c;
}

BusRelay::Answer BusRelay::outcome(const sync::BusRelayAsk& mail, const nexus::CommandResult& r) const {
    Answer a;
    const std::string as = sync::outsideBusName(mail.ai, prefixed_);
    if (r.end == End::Exited && r.code == 0) {
        // nova-bus send prints "<name> <id>" for each recipient.
        std::string id;
        const auto space = r.out.find(' ');
        if (r.out.starts_with(mail.to + " ") && space == mail.to.size()) {
            const auto end = r.out.find_first_of("\r\n", space + 1);
            id = r.out.substr(space + 1, end == std::string::npos ? std::string::npos : end - space - 1);
            if (id.empty() || id.size() > 64 || id.find_first_not_of("0123456789-") != std::string::npos) id.clear();
        }
        a.receipt = "Sent to " + mail.to + " on the message bus as " + as + (id.empty() ? "" : " (id " + id + ")") +
                    ".";
        return a;
    }
    if (r.end == End::TimedOut || r.end == End::Signaled) {
        const std::string how = r.end == End::TimedOut ? "it ran past " + std::to_string(kDeadlineSeconds) + " s"
                                                       : "it was stopped by signal " + std::to_string(r.code);
        a.why = "Not confirmed: nova-bus send did not finish (" + how + "), so the message may or may not have " +
                "reached " + mail.to + ". Ask " + mail.to + " before sending it again.";
        return a;
    }
    std::string cause;
    if (r.end == End::NotFound || r.end == End::NotStarted || r.code == 126 || r.code == 127) {
        cause = "the server could not run nova-secrets and nova-bus";
    } else if (const auto words = ownWords(r.err); sync::novaBusTooOld(words)) {
        cause = "nova-bus here does not take " + std::string(sync::kNexusServerFlag) + ", which the prefixed bus names "
                "need (" + std::string(sync::kPrefixedNamesNeed) + ")";
    } else if (!words.empty()) {
        cause = words;
    } else {
        cause = "nova-bus send exited " + std::to_string(r.code);
    }
    a.why = "Not sent to " + mail.to + ": " + cause + ". Send it again once that is put right.";
    return a;
}

void BusRelay::keep(const std::string& key, const Answer& a) {
    if (answered_.insert_or_assign(key, a).second) answeredOrder_.push_back(key);
    while (answeredOrder_.size() > kKeptAnswers) {
        answered_.erase(answeredOrder_.front());
        answeredOrder_.pop_front();
    }
}

bool BusRelay::knows(sync::SessionId session, const std::string& nonce) const {
    const auto key = keyOf(session, nonce);
    return running_.contains(key) || answered_.contains(key);
}

void BusRelay::ask(sync::SessionId session, pid_t pid, const std::string& nonce, const sync::BusRelayAsk& mail,
                   const Notes& notes) {
    auto key = keyOf(session, nonce);
    if (rerunFault_ && (running_.contains(key) || answered_.contains(key))) key += "#" + std::to_string(++reruns_);
    if (const auto running = running_.find(key); running != running_.end()) {
        running->second.pid = pid;   // waits on the relay running: one send, one answer, to the driver that asked last
        return;                      // (NeverTwice)
    }
    if (const auto done = answered_.find(key); done != answered_.end()) {
        Answer again = done->second;
        again.pid = pid;
        untold_.push_back(std::move(again));   // asked again: the same answer, never a second send
        return;
    }
    Answer refused{session, pid, nonce, {}, {}};
    const auto inbox = inboxes_.find(mail.ai);
    if (!rerunFault_ && notes.noted && notes.noted()) {
        // Sent by an image before this one (a swap since): its answer went then; it is never sent again.
        refused.why = "Not sent again: this message's send on the message bus was made once already, and answered "
                      "then.";
    } else if (!run_) {
        refused.why = "Not sent to " + mail.to + ": this nexus server cannot send on the message bus.";
    } else if (inbox == inboxes_.end()) {
        if (const auto problem = lookupProblems_.find(mail.ai); problem != lookupProblems_.end()) {
            refused.why = "Not sent to " + mail.to + ": temporary message bus lookup failure for " + mail.ai +
                          " (" + problem->second + "). Send it again shortly.";
        } else {
            refused.why = "Not sent to " + mail.to + ": " + mail.ai + " has no message bus inbox on this nexus server, "
                          "and an AI sends on the bus only from its own. Ask for its nova-config row to name the bus.";
        }
    } else if (notes.note && !notes.note()) {
        refused.why = "Not sent to " + mail.to + ": the server could not record the send before making it. Send it "
                      "again shortly.";
    } else {
        const nexus::Command c = command(inbox->second, mail);
        auto job = [run = run_, c, input = mail.body + "\n"] { return run(c, kDeadlineSeconds, input); };
        try {
            std::future<nexus::CommandResult> result =
                spawn_ ? spawn_(std::move(job)) : std::async(std::launch::async, std::move(job));
            running_.emplace(key, Running{session, pid, nonce, mail, std::move(result)});
            if (earlyFault_) {
                Answer early{session, pid, nonce, "Sent to " + mail.to + " on the message bus.", {}};
                untold_.push_back(std::move(early));
            }
            return;
        } catch (const std::system_error&) {
            refused.why = "Not sent to " + mail.to + ": the server could not start the send. Send it again shortly.";
        }
    }
    keep(key, refused);
    untold_.push_back(std::move(refused));
}

std::vector<BusRelay::Answer> BusRelay::answers() {
    for (auto it = running_.begin(); it != running_.end();) {
        auto& r = it->second;
        if (r.result.wait_for(0s) != std::future_status::ready) {
            ++it;
            continue;
        }
        nexus::CommandResult result;
        try {
            result = r.result.get();
        } catch (...) {
            result.end = End::NotStarted;
        }
        Answer a = outcome(r.mail, result);
        a.session = r.session;
        a.pid = r.pid;
        a.nonce = r.nonce;
        keep(it->first, a);
        untold_.push_back(std::move(a));
        it = running_.erase(it);
    }
    return std::exchange(untold_, {});
}

bool BusRelay::idle() const { return running_.empty() && untold_.empty(); }

} // namespace nexus::server
