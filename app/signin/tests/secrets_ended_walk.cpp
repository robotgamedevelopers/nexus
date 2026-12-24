// Trace walk: drives the secret desk's memory of ended requests (app/signin/secrets.h SecretDesk, with room for
// kKept of them, as models/SecretsEnded.tla runs it) with a seeded random walk and writes the trace as
// SecretsEndedTraceData.tla, for TLC to check against models/SecretsEnded.tla (models/SecretsEndedTrace.tla). No real
// files, clock or sockets: the time is the walk's counter, the account's file is a map, and the values are fake ones
// the walk makes up.
//
//   secrets_ended_walk <seed> <steps> <out.tla> [--faulty-oldest]
//
// Each step asks for an account's login (refused at once when one is open for it), cancels or expires an open request,
// or answers an open or expired one; each record holds the code's state after it: each request's state, its account,
// the ended requests the desk remembers (those stateOf still knows), and whose value each account's file holds.
//
// The fault shows the binding can fail:
//   --faulty-oldest  the desk forgets its oldest ended request whatever it is (SecretDesk::injectOldestFault), so a late
//                    answer for an expired request that is still the newest of its account is dropped (rejected: a
//                    step the spec cannot take to the code's state is a deadlock)

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "secrets.h"

namespace {

using namespace nexus;
namespace signin = nexus::app::signin;

const std::vector<std::string> kAccts{"a1", "a2"};
constexpr std::uint64_t kMaxRequests = 24;
constexpr std::size_t kKept = 2;
const char* const kWhat = "oauth-token";

std::uint64_t rngState = 0;
std::uint64_t next() {
    rngState ^= rngState >> 12;
    rngState ^= rngState << 25;
    rngState ^= rngState >> 27;
    return rngState * 2685821657736338717ULL;
}
std::size_t pick(std::size_t n) { return static_cast<std::size_t>(next() % n); }

std::string q(const std::string& s) { return "\"" + s + "\""; }

[[noreturn]] void fail(const std::string& what) {
    std::fprintf(stderr, "secrets_ended_walk: %s\n", what.c_str());
    std::exit(1);
}

// A fake value per request, of a token's shape: never a real token.
std::string valueOf(std::uint64_t id) { return "fakeEnded" + std::to_string(id) + "x"; }

struct Keeper : signin::SecretKeeper {
    std::map<std::string, std::string> files;
    signin::Kept keep(const std::string& account, const std::string&, const signin::SecretValue& value,
                    std::string*) override {
        files[account] = value.bytes();
        return signin::Kept::Durable;
    }
};

struct Walk {
    signin::SecretDesk desk{kKept};
    Keeper keeper;
    std::uint64_t now = 1000;
    std::uint64_t nextId = 1;
    std::map<std::uint64_t, std::string> st;     // each id's state, as the code last said it
    std::map<std::uint64_t, std::string> acct;
    std::set<std::uint64_t> lateOnce;           // the expired requests answered late, and not taken

    // The code's state of `id`; for one it no longer remembers, `ended` if the step just ended it (it may be forgotten
    // in the same step), else what it last said.
    void read(std::uint64_t id, const char* ended = nullptr) {
        static const char* const names[] = {"open", "stored", "refused", "dropped", "holding", "expired"};
        if (const std::optional<signin::SecretState> s = desk.stateOf(id)) {
            st[id] = names[static_cast<int>(*s)];
        } else if (ended != nullptr) {
            st[id] = ended;
        }
    }

    std::vector<std::uint64_t> in(const char* state) const {
        std::vector<std::uint64_t> out;
        for (const auto& [id, s] : st) {
            if (s == state) {
                out.push_back(id);
            }
        }
        return out;
    }

    std::string record() const {
        std::string o = "next |-> " + std::to_string(nextId) + ", st |-> (";
        for (std::uint64_t id = 1; id <= kMaxRequests; ++id) {
            auto it = st.find(id);
            o += std::string(id == 1 ? "" : " @@ ") + std::to_string(id) + " :> " +
                q(it == st.end() ? "unused" : it->second);
        }
        o += "), acct |-> (";
        for (std::uint64_t id = 1; id <= kMaxRequests; ++id) {
            auto it = acct.find(id);
            o += std::string(id == 1 ? "" : " @@ ") + std::to_string(id) + " :> " +
                q(it == acct.end() ? "none" : it->second);
        }
        o += "), kept |-> {";
        bool first = true;
        for (std::uint64_t id = 1; id <= kMaxRequests; ++id) {
            const std::optional<signin::SecretState> s = desk.stateOf(id);
            if (s == signin::SecretState::Refused || s == signin::SecretState::Expired || s == signin::SecretState::Stored) {
                o += std::string(first ? "" : ", ") + std::to_string(id);
                first = false;
            }
        }
        o += "}, file |-> (";
        for (std::size_t i = 0; i < kAccts.size(); ++i) {
            std::uint64_t holder = 0;
            auto f = keeper.files.find(kAccts[i]);
            for (std::uint64_t id = 1; f != keeper.files.end() && id <= kMaxRequests; ++id) {
                if (f->second == valueOf(id)) {
                    holder = id;
                }
            }
            o += std::string(i == 0 ? "" : " @@ ") + q(kAccts[i]) + " :> " + std::to_string(holder);
        }
        return o + ")";
    }
};

} // namespace

int main(int argc, char** argv) {
    std::vector<std::string> args;
    bool faulty = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-oldest") == 0) {
            faulty = true;
        } else {
            args.emplace_back(argv[i]);
        }
    }
    if (args.size() != 3) {
        std::fprintf(stderr, "usage: secrets_ended_walk <seed> <steps> <out.tla> [--faulty-oldest]\n");
        return 2;
    }
    rngState = std::strtoull(args[0].c_str(), nullptr, 10) * 0x9E3779B97F4A7C15ULL + 1;
    const long steps = std::strtol(args[1].c_str(), nullptr, 10);

    Walk w;
    if (faulty) {
        w.desk.injectOldestFault();
    }
    std::vector<std::string> records{"[op |-> \"init\", " + w.record() + "]"};
    std::map<std::string, std::size_t> taken;
    std::size_t lateExpired = 0;
    for (long step = 0; step < steps; ++step) {
        ++w.now;
        const std::size_t choice = pick(100);
        const std::vector<std::uint64_t> open = w.in("open");
        const std::vector<std::uint64_t> expired = w.in("expired");
        std::string op;
        std::string fields;
        if (choice < 30) {
            if (w.nextId > kMaxRequests) {
                continue;
            }
            const std::string a = kAccts[pick(kAccts.size())];
            const std::uint64_t id = w.nextId++;
            w.desk.ask(id, signin::SecretAsker{1, id, "f"}, a, kWhat, "the walk asks", true, w.now);
            w.acct[id] = a;
            w.read(id, "refused");
            op = "ask";
            fields = "a |-> " + q(a);
        } else if (choice < 45) {
            if (open.empty()) {
                continue;
            }
            const std::uint64_t id = open[pick(open.size())];
            w.desk.cancel(id);
            w.read(id, "refused");
            op = "cancel";
            fields = "id |-> " + std::to_string(id);
        } else if (choice < 65) {
            // The oldest open request's deadline: it alone expires (each was asked at its own millisecond).
            const std::optional<std::uint64_t> due = w.desk.deadline();
            if (!due || open.empty()) {
                continue;
            }
            std::uint64_t oldest = open[0];
            for (std::uint64_t id : open) {
                oldest = id < oldest ? id : oldest;
            }
            w.now = *due > w.now ? *due : w.now;
            if (w.desk.expire(w.now).replies.size() != 1) {
                fail("a deadline expired other than one request");
            }
            w.read(oldest, "expired");
            if (w.st[oldest] != "expired") {
                fail("the oldest open request did not expire");
            }
            op = "expire";
            fields = "id |-> " + std::to_string(oldest);
        } else {
            // An expired one answered late once is not answered again (the code's answer would be the same).
            std::vector<std::uint64_t> answerable = open;
            for (std::uint64_t id : expired) {
                if (w.lateOnce.count(id) == 0) {
                    answerable.push_back(id);
                }
            }
            if (answerable.empty()) {
                continue;
            }
            const std::uint64_t id = answerable[pick(answerable.size())];
            const bool wasExpired = w.st[id] == "expired";
            const signin::SecretEffects e = w.desk.answer(id, signin::SecretValue(valueOf(id)), w.keeper, w.now);
            w.read(id, w.keeper.files[w.acct[id]] == valueOf(id) ? "stored" : nullptr);
            if (wasExpired && w.st[id] == "expired") {
                ++lateExpired;
                w.lateOnce.insert(id);
            }
            for (const signin::SecretLog& l : e.log) {
                if (l.line().find(valueOf(id)) != std::string::npos) {
                    fail("a log line carries the value");
                }
            }
            op = "answer";
            fields = "id |-> " + std::to_string(id);
        }
        // Every other request's state as the code says it (an ask refused at once ends nothing else; a cancel, an
        // expiry or an answer ends only its own), for those it still remembers.
        for (const auto& [id, s] : w.acct) {
            w.read(id);
        }
        records.push_back("[op |-> " + q(op) + ", " + fields + ", " + w.record() + "]");
        ++taken[op];
    }

    std::ofstream out(args[2]);
    out << "---- MODULE SecretsEndedTraceData ----\n"
           "\\* Written by app/signin/tests/secrets_ended_walk: seed " << args[0] << ", " << steps << " steps"
        << (faulty ? ", faulty oldest" : "") << ".\n"
        << "EXTENDS TLC\n"
        << "TraceAccounts == {\"a1\", \"a2\"}\n"
        << "TraceMaxRequests == " << kMaxRequests << "\n"
        << "TraceKept == " << kKept << "\n"
        << "Trace == <<\n";
    for (std::size_t i = 0; i < records.size(); ++i) {
        out << "  " << records[i] << (i + 1 < records.size() ? ",\n" : "\n");
    }
    out << ">>\n====\n";
    if (!out) {
        std::fprintf(stderr, "secrets_ended_walk: could not write %s\n", args[2].c_str());
        return 1;
    }
    std::string coverage;
    for (const auto& [name, n] : taken) {
        coverage += " " + name + "=" + std::to_string(n);
    }
    std::printf("secrets_ended_walk: records %zu; taken:%s; late answers for expired requests: %zu\n", records.size(),
                coverage.c_str(), lateExpired);
    return 0;
}
