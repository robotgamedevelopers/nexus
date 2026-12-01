// A random walk of the real Hub holding bus messages behind the person's queue (src/sync/hub.cpp deliverBus,
// serveMail, give) on a DurableStore over MemFs, for models/BusHoldTrace.tla. Peer messages are native sends from ada
// to bo (Hub::sendBus); the person's queued prompts and bo's turns are what nexus-server's supervisor commits for them
// (a queue's prompt, the queue's oldest taken into waiting, a turn opened on the oldest waiting, the turn's end), played
// here as store steps, as the store sees them. A message given while a turn is open is steered into it, as a driver
// that names steer takes it. A restart drops what is not synced (nothing: no batch) and cuts an open turn.
//
//   bus_hold_walk SEED STEPS <out.tla> [--faulty-refuse]
//
// --faulty-refuse: a message behind the person's queue refused, as before it was held (Hub::testRefuseBehindQueue),
// which TLC must reject (BusHoldTrace TraceMatches; BusHold NeverLost).
#include "server/durable.h"
#include "store/fs.h"
#include "sync/hub.h"

#include <cstdio>
#include <fstream>
#include <functional>
#include <iostream>
#include <optional>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace nexus;
using namespace nexus::sync;
using server::DurableStore;

constexpr SessionId kAda = 1, kBo = 2;
constexpr int kMail = 60, kPrompts = 30;

// A prompt's name in the model: a peer message's subject ("m3"), or the person's prompt as it is ("p2").
std::string nameOf(const std::string& prompt) {
    const auto at = prompt.find("\nSubject: ");
    if (at == std::string::npos) return prompt;
    const auto end = prompt.find('\n', at + 10);
    return prompt.substr(at + 10, end - at - 10);
}

class AI final : public Responder {
public:
    std::function<const StoredSession*(SessionId)> find;
    std::vector<std::string>* given = nullptr;
    std::function<void()> onSent;
    SessionInfo defaults(const std::string& name) const override { return {name, "driver", {}, {}, {}}; }
    // Into the open turn (steered), or waiting for the next: as Drivers::prepareBus admits it.
    std::vector<SessionChange> prepareBus(SessionId id, const std::string& prompt, std::string&) override {
        const auto* s = find(id);
        if (s->driver.openTurn != 0) {
            steered_ = nameOf(prompt);
            return {};
        }
        auto d = s->driver;
        d.waiting.push_back(prompt);
        return {SessionChange{nullptr, {}, d}};
    }
    std::vector<SessionChange> send(SessionId, const std::string&) override { throw std::logic_error("send"); }
    std::vector<SessionChange> queue(SessionId, const std::string&) override { throw std::logic_error("queue"); }
    std::vector<SessionChange> stop(SessionId) override { return {}; }
    void sent(SessionId, bool committed) override {
        if (committed && steered_) given->push_back(*steered_);
        steered_.reset();
        if (onSent) onSent();
    }
    void configured(SessionId, const SessionInfo&) override {}

private:
    std::optional<std::string> steered_;
};

std::string seq(const std::vector<std::string>& names) {
    std::string out = "<<";
    for (std::size_t i = 0; i < names.size(); ++i) out += (i ? ", \"" : "\"") + names[i] + "\"";
    return out + ">>";
}

std::string set(const std::set<std::string>& names) {
    std::string out = "{";
    bool first = true;
    for (const auto& n : names) {
        out += (first ? "\"" : ", \"") + n + "\"";
        first = false;
    }
    return out + "}";
}

void walk(std::ostream& out, unsigned seed, int steps, bool faulty) {
    store::MemFs fs;
    AI ai;
    std::vector<std::string> given;
    std::set<std::string> lost;
    std::unique_ptr<DurableStore> store;
    std::unique_ptr<Hub> hub;
    std::string why;
    ai.given = &given;
    ai.find = [&](SessionId id) { return store->find(id); };
    auto must = [&](bool ok, const char* what) {
        if (!ok) throw std::runtime_error(std::string(what) + ": " + why);
    };
    auto open = [&] {
        hub.reset();
        store = std::make_unique<DurableStore>();
        must(store->open(fs, "store", &why), "open");
        hub = std::make_unique<Hub>(*store, Limits{}, &ai);
        accounts::Registry registry;
        for (const auto* name : {"ada", "bo"}) registry.ais.push_back({name, {}, {}, {}});
        hub->useAccounts(registry, nullptr);
        if (faulty) hub->testRefuseBehindQueue();
    };
    open();
    for (const auto* name : {"ada", "bo"}) {
        Action a;
        a.num = store->applied("w") + 1;
        a.kind = ActionKind::Ensure;
        a.aiName = name;
        must(hub->apply(a, &why, "w"), "ensure");
    }
    if (!store->find(kAda) || !store->find(kBo)) throw std::runtime_error("no sessions");

    out << "---- MODULE BusHoldTraceData ----\n";
    std::vector<std::string> mail, prompts;
    for (int i = 1; i <= kMail; ++i) mail.push_back("m" + std::to_string(i));
    for (int i = 1; i <= kPrompts; ++i) prompts.push_back("p" + std::to_string(i));
    out << "TraceMail == " << set({mail.begin(), mail.end()}) << "\nTracePrompts == "
        << set({prompts.begin(), prompts.end()}) << "\nTrace == <<\n";
    bool first = true;
    auto record = [&](const std::string& op, const std::string& x = {}, bool queued = false) {
        const auto* s = store->find(kBo);
        std::vector<std::string> queue, held, waiting;
        for (const auto& q : s->queue) queue.push_back(q);
        for (const auto& m : s->mail) held.push_back(nameOf(m.prompt));
        for (const auto& w : s->driver.waiting) waiting.push_back(nameOf(w));
        out << (first ? "" : ",\n") << "[op |-> \"" << op << "\", x |-> \"" << x << "\", queued |-> "
            << (queued ? "TRUE" : "FALSE") << ", queue |-> " << seq(queue) << ", held |-> " << seq(held)
            << ", waiting |-> " << seq(waiting) << ", turn |-> " << (s->driver.openTurn ? "TRUE" : "FALSE")
            << ", given |-> " << seq(given) << ", lost |-> " << set(lost) << "]";
        first = false;
    };
    bool serving = false;
    ai.onSent = [&] {
        if (serving) record("release");
    };
    record("init");

    std::mt19937 rng(seed);
    int sentMail = 0, queuedPrompts = 0;
    for (int step = 0; step < steps; ++step) {
        const auto* bo = store->find(kBo);
        const bool turn = bo->driver.openTurn != 0;
        std::vector<std::pair<std::string, int>> ops;
        if (sentMail < kMail) ops.push_back({"send", 3});
        if (queuedPrompts < kPrompts) ops.push_back({"queue", 2});
        if (!bo->mail.empty()) ops.push_back({"serve", 2});
        if (!turn && bo->driver.waiting.empty() && !bo->queue.empty()) ops.push_back({"take", 2});
        if (!turn && !bo->driver.waiting.empty()) ops.push_back({"start", 2});
        if (turn) ops.push_back({"end", 2});
        ops.push_back({"restart", 1});
        int total = 0;
        for (const auto& [op, weight] : ops) total += weight;
        int pick = std::uniform_int_distribution<int>(0, total - 1)(rng);
        std::string op;
        for (const auto& [name, weight] : ops) {
            if (pick < weight) {
                op = name;
                break;
            }
            pick -= weight;
        }
        if (op == "send") {
            const auto m = mail[sentMail++];
            char nonce[33];
            std::snprintf(nonce, sizeof nonce, "%032x", sentMail);
            const auto receipt = hub->sendBus(kAda, nonce, "bo", m, m, {}, why);
            if (receipt.empty()) {
                if (!faulty) throw std::runtime_error("send " + m + " refused: " + why);
                lost.insert(m);
            }
            // A retry of the same send is answered the same, and changes nothing.
            if (hub->sendBus(kAda, nonce, "bo", m, m, {}, why) != receipt && !faulty)
                throw std::runtime_error("the retry of " + m + " was answered differently");
            record("send", m, receipt.find("\nQueued: ") != std::string::npos);
        } else if (op == "queue") {
            const auto p = prompts[queuedPrompts++];
            must(store->commit(kBo, {SessionChange{nullptr, p}}, {}, 0, &why), "queue");
            record("queue", p);
        } else if (op == "serve") {
            serving = true;
            hub->serveMail();
            serving = false;
        } else if (op == "take") {
            auto d = bo->driver;
            d.waiting = {bo->queue.front()};
            must(store->commit(kBo, {takeQueued(), SessionChange{nullptr, {}, d}}, {}, 0, &why), "take");
            record("take");
        } else if (op == "start") {
            auto d = bo->driver;
            given.push_back(nameOf(d.waiting.front()));
            d.waiting.erase(d.waiting.begin());
            d.openTurn = d.nextTurn++;
            must(store->commit(kBo, {SessionChange{nullptr, {}, d}}, {}, 0, &why), "start");
            record("start");
        } else if (op == "end") {
            auto d = bo->driver;
            d.openTurn = 0;
            must(store->commit(kBo, {SessionChange{nullptr, {}, d}}, {}, 0, &why), "end");
            record("end");
        } else {
            hub.reset();
            store.reset();
            fs.crash(fs.plan_all(false));
            open();
            // The server cuts a turn left open when it stopped (models/Supervisor.tla).
            if (auto d = store->find(kBo)->driver; d.openTurn != 0) {
                d.openTurn = 0;
                must(store->commit(kBo, {SessionChange{nullptr, {}, d}}, {}, 0, &why), "cut");
            }
            record("restart");
        }
    }
    out << "\n>>\n====\n";
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 4 && argc != 5) {
        std::cerr << "usage: bus_hold_walk SEED STEPS <out.tla> [--faulty-refuse]\n";
        return 2;
    }
    const bool faulty = argc == 5;
    if (faulty && std::string(argv[4]) != "--faulty-refuse") return 2;
    try {
        std::ofstream out(argv[3]);
        out.exceptions(std::ios::badbit | std::ios::failbit);
        walk(out, static_cast<unsigned>(std::stoul(argv[1])), std::stoi(argv[2]), faulty);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
