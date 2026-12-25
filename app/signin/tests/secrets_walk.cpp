// Trace walk: drives the secret dialog's code (secrets.h through signin_hub.h, with each window's SecretPrompt) with a
// seeded random walk and writes the trace as SecretsTraceData.tla, for TLC to check against models/Secrets.tla
// (models/SecretsTrace.tla). It is v1.0.80's tests/sync/secrets_walk.cpp over v2's hub: no files, no clock, no sockets,
// no processes. The time is the walk's counter, the accounts' files a map behind the hub's SecretKeeper.
//
//   secrets_walk <seed> <steps> <out.tla> [--faulty-store-late | --faulty-echo | --faulty-unanswered |
//                                          --faulty-reply-echo | --faulty-retire-silent]
//
// The pieces are the real ones: the hub's ask_secret, act, expire_secrets, retry_secrets, reask_secrets, retire_paste
// and drop_secrets (a restart is a new hub over the same ids and files); each window's state is the hub's state_for in
// its own bytes (encode_state, decode_state), and each answer or cancel an action in its own (encode_action,
// decode_action). After each step the code's whole state is recorded as the model's variables. Every reply, note, log
// line and state is searched for every made-up value (leak_scan.h) from the bytes that place received, and one found is
// written as that value, which the model's NoSecretIn* properties refuse.
//
// The faults show the binding can fail:
//   --faulty-store-late     an answer for a request that ended is stored all the same
//   --faulty-echo           the desk's log line of a stored answer carries the value (SecretDesk::injectEchoFault)
//   --faulty-unanswered     an AI's answer never reaches it
//   --faulty-reply-echo     an AI's answer carries the value
//   --faulty-retire-silent  a retired login's requests end and nothing says so

#include "leak_scan.h"
#include "private_state.h"
#include "secrets.h"
#include "signin_hub.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace nexus;
namespace signin = nexus::app::signin;

const std::vector<std::string> kAccts{"a1", "a2"};
const std::vector<std::string> kClients{"c1", "c2"};
constexpr std::uint64_t kMaxRequests = 16;
constexpr std::uint64_t kMaxRestarts = 2;
constexpr std::uint64_t kMaxFailures = 4;
const char* const kNone = "none";
const char* const kWhat = "oauth-token";

// The fake values, made up here: never a real token. Each is a token of the model (v1, v2; b1, not of the shape of a
// token: two words, so the server refuses it "malformed").
const std::vector<std::string> kValues{"fakeWk7Hq2Lone", "fakeWk9Zx4Ptwo", "fakeWk3Rb bad"};
const std::vector<std::string> kTokens{"v1", "v2", "b1"};

std::uint64_t rngState = 0;

std::uint64_t next() {
    rngState ^= rngState >> 12;
    rngState ^= rngState << 25;
    rngState ^= rngState >> 27;
    return rngState * 2685821657736338717ULL;
}
std::size_t pick(std::size_t n) { return static_cast<std::size_t>(next() % n); }

std::string q(const std::string& s) { return "\"" + s + "\""; }

// A value's token as the trace writes it: a model value (v1, v2: SecretsTraceData's constants, made model values by
// SecretsTrace.cfg, as the model checks' configs make theirs), or the string "none". A model value, unlike a string,
// compares with the ids beside it in a record (Secrets.tla NoValueIn).
std::string val(const std::string& token) { return token == kNone ? q(token) : token; }

[[noreturn]] void fail(const std::string& what) {
    std::fprintf(stderr, "secrets_walk: %s\n", what.c_str());
    std::exit(1);
}

// The token of the value `text` gives away (leak_scan.h), or empty.
std::string leaked(const std::string& text) {
    static const std::vector<test::LeakScan> scans{test::LeakScan(kValues[0]), test::LeakScan(kValues[1]),
                                                   test::LeakScan(kValues[2])};
    for (std::size_t i = 0; i < scans.size(); ++i) {
        if (scans[i].in(text)) {
            return kTokens[i];
        }
    }
    return std::string();
}

// Fails if `text`, which `where` names, gives a value away: for the places the model has no variable for.
void clean(const std::string& text, const std::string& where) {
    if (!leaked(text).empty()) {
        fail("a value reached " + where);
    }
}

// The field of a record for text that may hold a value: the token of the value it gives away, else `field` quoted.
std::string orToken(const std::string& bytes, const std::string& field) {
    const std::string t = leaked(bytes);
    return t.empty() ? "\"" + field + "\"" : t;
}

// The token of a value, or of what was pasted for it (with a line break or spaces at its ends).
std::string tokenOf(const std::string& pasted) {
    const std::size_t first = pasted.find_first_not_of(" \t\r\n");
    const std::size_t last = pasted.find_last_not_of(" \t\r\n");
    const std::string value = first == std::string::npos ? std::string() : pasted.substr(first, last - first + 1);
    for (std::size_t i = 0; i < kValues.size(); ++i) {
        if (kValues[i] == value) {
            return kTokens[i];
        }
    }
    fail("a value the walk never typed: " + std::to_string(pasted.size()) + " bytes");
}
// The accounts' files. Each value written durably is counted. While the walk's disk fails (Secrets.tla DiskFails) a
// write either fails before the file is touched, or reaches it with its durability unconfirmed.
struct Keeper : signin::SecretKeeper {
    std::map<std::string, std::string> files;
    std::size_t writes = 0;
    bool failing = false;
    signin::Kept keep(const std::string& account, const std::string& what, const signin::SecretValue& value,
                      std::string* why) override {
        if (what != kWhat) fail("a file no account has was written");
        if (failing) {
            if (pick(2) == 0) {
                *why = "the disk is full (the walk's)";
                return signin::Kept::Failed;
            }
            files[account] = value.bytes();
            *why = "the sync of its directory failed (the walk's)";
            return signin::Kept::Unconfirmed;
        }
        files[account] = value.bytes();
        ++writes;
        return signin::Kept::Durable;
    }
    std::optional<std::string> file(const std::string& account) const {
        const auto it = files.find(account);
        return it == files.end() ? std::nullopt : std::optional<std::string>(it->second);
    }
};

struct Window {
    std::string name;
    bool conn = true;
    signin::SecretPrompt prompt;
    std::string leak;               // the token of a value a state sent to it gave away, if one did
};

struct Flight {
    signin::PrivateBytes wire;      // the action as it travels, before it is sealed
    std::uint64_t id = 0;
    bool secret = false;
    std::string token;              // the value's token, or none for a cancel
};

struct Req {
    std::string st = "unused";
    std::string acct = kNone;
    std::string asker = kNone;
};

// What an asker hears, as its tool answer would be written.
std::string reply_text(const signin::SecretReply& r) {
    return std::string(r.stored ? "stored" : "refused: " + r.reason);
}

struct Walk {
    std::map<std::string, std::uint64_t> ids;   // the durable sequences: they outlive a hub
    Keeper keeper;
    std::unique_ptr<signin::SignInHub> hub;
    std::uint64_t now = 1000;
    std::string verified;                       // the account given an email, so that it signs in in the browser
    std::string fault;
    std::size_t* faults = nullptr;
    std::vector<std::pair<signin::SecretReply, std::string>> answers;   // this step's, with the text each is told
    std::vector<signin::SecretNote> notes;
    std::vector<signin::SecretLog> logged;
    std::vector<Window> windows;
    std::vector<Flight> up;
    std::map<std::uint64_t, Req> req;           // what each id was asked as, and its state as last reported
    std::map<std::uint64_t, std::size_t> stores;
    std::set<std::string> replies;              // every answer so far, as model records
    std::set<std::uint64_t> answeredIds;
    std::vector<std::string> transcript;        // this step's lines, as model records
    std::vector<std::string> log;
    std::uint64_t restarts = 0;
    std::uint64_t failures = 0;
    std::map<std::uint64_t, std::string> taken;   // the token of each value the server took (Secrets.tla taken)
    std::map<std::uint64_t, std::string> heldTok; // the token of each value the server holds while its state is holding
    std::set<std::uint64_t> lost;               // the requests whose held value went with a restart
    std::set<std::uint64_t> retired;            // the requests whose held value was discarded: its login retired
    std::uint64_t num = 0;
    std::map<signin::SessionId, std::string> askerNames{{0, "nexus"}, {1, "s1"}, {2, "s2"}};
    bool echoFault = false;

    Walk(const std::string& faultyMode, std::size_t* faultCount) : fault(faultyMode), faults(faultCount) {
        for (const std::string& c : kClients) {
            Window w;
            w.name = c;
            windows.push_back(std::move(w));
        }
        start();
    }

    // The server's start: a hub over the ids and the files, two AIs with a session each, both linked to both accounts.
    void start() {
        signin::SignInHub::Env env;
        env.mint = [this](const std::string& sequence, std::string*) {
            return std::optional<std::uint64_t>(++ids[sequence]);
        };
        env.accounts = [this] {
            std::vector<signin::HubAccount> out;
            for (const std::string& a : kAccts) {
                out.push_back({a, "claude", a == verified ? "walk@example.com" : ""});
            }
            return out;
        };
        env.linked = [](const std::string&, const std::string&) { return true; };
        env.session = [](signin::SessionId id) {
            return id == 1 || id == 2
                       ? std::optional<signin::HubSession>(signin::HubSession{id == 1 ? "f" : "g", kAccts[0], false})
                       : std::nullopt;
        };
        env.answered = [this](const signin::SecretReply& r) {
            std::string text = reply_text(r);
            if (r.asker.session != 0 && fault == "unanswered") {
                ++*faults;
                return;
            }
            if (r.asker.session != 0 && r.stored && fault == "reply-echo") {
                text += " " + keeper.file(r.account).value_or(std::string());
                ++*faults;
            }
            answers.emplace_back(r, text);
        };
        env.noted = [this](const signin::SecretNote& n) { notes.push_back(n); };
        env.logged = [this](const signin::SecretLog& l) { logged.push_back(l); };
        env.log = [](const std::string&) {};
        env.takers = [this] {
            return std::any_of(windows.begin(), windows.end(), [](const Window& w) { return w.conn; });
        };
        env.now_ms = [this] { return now; };
        hub = std::make_unique<signin::SignInHub>(std::move(env), &keeper);
        if (echoFault) hub->inject_echo_fault();
    }

    std::uint64_t nextId() const {
        const auto it = ids.find(signin::kSecretIdsClient);
        return (it == ids.end() ? 0 : it->second) + 1;
    }

    // The step's effects, as the model's records, each from the bytes its place received: a record whose bytes give a
    // value away carries that value's token, which the model's NoSecretIn* properties refuse.
    void take() {
        transcript.clear();
        log.clear();
        for (const signin::SecretNote& n : notes) {
            transcript.push_back("[id |-> " + std::to_string(n.id) + ", what |-> " + orToken(n.text, n.what) +
                                 ", acct |-> " + q(n.account) + "]");
        }
        for (const signin::SecretLog& l : logged) {
            log.push_back("[id |-> " + std::to_string(l.id) + ", event |-> " + orToken(l.line(), l.event) + "]");
        }
        for (const auto& [r, text] : answers) {
            if (!answeredIds.insert(r.id).second) {
                fail("request " + std::to_string(r.id) + " was answered twice");
            }
            replies.insert("[id |-> " + std::to_string(r.id) + ", asker |-> " + q(askerNames.at(r.asker.session)) +
                           ", outcome |-> " + q(r.stored ? "stored" : "refused") + ", reason |-> " +
                           orToken(text, r.stored ? kNone : r.reason) + "]");
        }
        notes.clear();
        logged.clear();
        answers.clear();
        // Each request's state, as the hub reports it; one it no longer knows (from before a restart) keeps the last.
        for (auto& [id, r] : req) {
            if (const std::optional<signin::SecretState> s = hub->secrets().stateOf(id)) {
                static const char* const names[] = {"open", "stored", "refused", "dropped", "holding", "expired"};
                r.st = names[static_cast<int>(*s)];
            }
        }
        // The server holds a value only while its request is holding.
        for (auto it = heldTok.begin(); it != heldTok.end();) {
            it = req[it->first].st == "holding" ? std::next(it) : heldTok.erase(it);
        }
    }

    // A function of the ids to tokens, with "none" for an id not in `m`.
    static std::string byId(const std::map<std::uint64_t, std::string>& m) {
        std::string out = "(";
        for (std::uint64_t id = 1; id <= kMaxRequests; ++id) {
            auto it = m.find(id);
            out += std::string(id == 1 ? "" : " @@ ") + std::to_string(id) + " :> " +
                val(it == m.end() ? std::string(kNone) : it->second);
        }
        return out + ")";
    }

    // A diff sent to the window that gave a value away is a request in its view holding that value.
    std::string viewOf(const Window& w) const {
        std::string out = "{";
        bool first = true;
        for (const signin::SecretRequest& r : w.prompt.view()) {
            out += std::string(first ? "" : ", ") + "[id |-> " + std::to_string(r.id) + ", acct |-> " + q(r.account) +
                ", asker |-> " + q(askerNames.at(r.asker)) + "]";
            first = false;
        }
        if (!w.leak.empty()) {
            out += std::string(first ? "" : ", ") + "[id |-> 0, acct |-> " + w.leak + ", asker |-> " + q(kNone) + "]";
        }
        return out + "}";
    }

    std::string dialogOf(const Window& w) const {
        const signin::SecretRequest* r = w.prompt.showing();
        const std::string& typed = w.prompt.typed().bytes();
        return "[id |-> " + std::to_string(r != nullptr ? r->id : 0) + ", typed |-> " +
            val(typed.empty() ? std::string(kNone) : tokenOf(typed)) + "]";
    }

    std::string doneOf(const Window& w) const {
        std::string out = "{";
        bool first = true;
        for (std::uint64_t id : w.prompt.answered()) {
            out += std::string(first ? "" : ", ") + std::to_string(id);
            first = false;
        }
        return out + "}";
    }

    template <class F>
    std::string byClient(F f) const {
        std::string out = "(";
        for (std::size_t i = 0; i < windows.size(); ++i) {
            out += std::string(i == 0 ? "" : " @@ ") + q(windows[i].name) + " :> " + f(windows[i]);
        }
        return out + ")";
    }

    static std::string set(const std::vector<std::string>& items) {
        std::set<std::string> s(items.begin(), items.end());
        std::string out = "{";
        bool first = true;
        for (const std::string& x : s) {
            out += std::string(first ? "" : ", ") + x;
            first = false;
        }
        return out + "}";
    }

    static std::string flight(const Flight& m) {
        return "[id |-> " + std::to_string(m.id) + ", kind |-> " + q(m.secret ? "secret" : "cancel") + ", v |-> " +
            val(m.secret ? m.token : kNone) + "]";
    }

    std::string record() {
        std::ostringstream o;
        o << "next |-> " << nextId() << ", req |-> (";
        for (std::uint64_t id = 1; id <= kMaxRequests; ++id) {
            auto it = req.find(id);
            const Req r = it == req.end() ? Req{} : it->second;
            o << (id == 1 ? "" : " @@ ") << id << " :> [st |-> " << q(r.st) << ", acct |-> " << q(r.acct)
              << ", asker |-> " << q(r.asker) << "]";
        }
        o << "), conn |-> " << byClient([](const Window& w) { return std::string(w.conn ? "TRUE" : "FALSE"); });
        o << ", view |-> " << byClient([this](const Window& w) { return viewOf(w); });
        o << ", dialog |-> " << byClient([this](const Window& w) { return dialogOf(w); });
        o << ", done |-> " << byClient([this](const Window& w) { return doneOf(w); });
        std::vector<std::string> flights;
        for (const Flight& m : up) {
            flights.push_back(flight(m));
        }
        o << ", up |-> " << set(flights) << ", file |-> (";
        for (std::size_t i = 0; i < kAccts.size(); ++i) {
            const std::optional<std::string> file = keeper.file(kAccts[i]);
            o << (i == 0 ? "" : " @@ ") << q(kAccts[i]) << " :> " << val(file ? tokenOf(*file) : std::string(kNone));
        }
        o << "), stores |-> (";
        for (std::uint64_t id = 1; id <= kMaxRequests; ++id) {
            auto it = stores.find(id);
            o << (id == 1 ? "" : " @@ ") << id << " :> " << (it == stores.end() ? 0 : it->second);
        }
        o << "), replies |-> " << set(std::vector<std::string>(replies.begin(), replies.end()))
          << ", transcript |-> " << set(transcript) << ", log |-> " << set(log) << ", restarts |-> " << restarts
          << ", disk |-> " << q(keeper.failing ? "failing" : "ok") << ", failures |-> " << failures
          << ", held |-> " << byId(heldTok) << ", taken |-> " << byId(taken) << ", lost |-> {";
        bool first = true;
        for (std::uint64_t id : lost) {
            o << (first ? "" : ", ") << id;
            first = false;
        }
        o << "}";
        o << ", retired |-> {";
        first = true;
        for (std::uint64_t id : retired) {
            o << (first ? "" : ", ") << id;
            first = false;
        }
        o << "}";
        return o.str();
    }
    // The window receives its state from the server, in its own bytes: false when its view and dialog are as they were.
    bool sync(Window& w) {
        const std::string before = viewOf(w) + dialogOf(w);
        const signin::PrivateBytes wire = signin::encode_state(hub->state_for("tok" + w.name));
        if (const std::string t = leaked(std::string(reinterpret_cast<const char*>(wire.data()), wire.size()));
                !t.empty()) {
            w.leak = t;
        }
        signin::PrivateState got;
        if (!signin::decode_state(wire.data(), wire.size(), got)) {
            fail("a state the server made did not read back");
        }
        w.prompt.received(got.requests);
        return viewOf(w) + dialogOf(w) != before;
    }

    // An answer or a cancel, as the window sends it: one action, encoded.
    void send(signin::PrivateAction action, const std::string& token) {
        clean(signin::describe(action), "an action's description");
        action.num = ++num;
        up.push_back(Flight{signin::encode_action(action), action.request,
                            action.kind == signin::PrivateActionKind::SecretAnswer, token});
    }

    bool inFlight(std::uint64_t id, bool secret, const std::string& token) const {
        return std::any_of(up.begin(), up.end(), [&](const Flight& m) {
            return m.id == id && m.secret == secret && (!secret || m.token == token);
        });
    }
};

} // namespace

int main(int argc, char** argv) {
    std::string faulty;
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-store-late") == 0) {
            faulty = "store-late";
        } else if (std::strcmp(argv[i], "--faulty-echo") == 0) {
            faulty = "echo";
        } else if (std::strcmp(argv[i], "--faulty-unanswered") == 0) {
            faulty = "unanswered";
        } else if (std::strcmp(argv[i], "--faulty-reply-echo") == 0) {
            faulty = "reply-echo";
        } else if (std::strcmp(argv[i], "--faulty-retire-silent") == 0) {
            faulty = "retire-silent";
        } else {
            args.emplace_back(argv[i]);
        }
    }
    if (args.size() != 3) {
        std::fprintf(stderr,
            "usage: secrets_walk <seed> <steps> "
            "[--faulty-store-late | --faulty-echo | --faulty-unanswered | --faulty-reply-echo | --faulty-retire-silent] "
            "<out.tla>\n");
        return 2;
    }
    rngState = std::strtoull(args[0].c_str(), nullptr, 10) * 0x9E3779B97F4A7C15ULL + 1;
    const long steps = std::strtol(args[1].c_str(), nullptr, 10);

    std::size_t faults = 0;
    Walk w(faulty, &faults);
    if (faulty == "echo") {
        w.echoFault = true;
        w.hub->inject_echo_fault();
    }
    w.take();
    std::vector<std::string> records;
    records.push_back("[op |-> \"init\", " + w.record() + "]");
    std::map<std::string, std::size_t> taken;

    for (long step = 0; step < steps; ++step) {
        ++w.now;
        std::string op;
        std::string fields;
        const std::size_t choice = pick(1000);
        Window& c = w.windows[pick(w.windows.size())];
        if (w.hub->reask_pending() && choice < 60 && w.nextId() <= kMaxRequests) {
            // nexus's own ask whose paste was refused malformed, asked again (SignInHub::reask_secrets): an ask by nexus, or
            // none when one is open or held for the account by now.
            const std::uint64_t id = w.nextId();
            const std::optional<std::string> acct = w.hub->reask_secrets();
            if (!acct) {
                continue;
            }
            op = "ask";
            w.req[id] = Req{"open", *acct, "nexus"};
            fields = "asker |-> " + q("nexus") + ", acct |-> " + q(*acct);
        } else if (choice < 15) {
            if (w.nextId() > kMaxRequests) {
                continue;
            }
            const std::vector<signin::SessionId> askers{0, 1, 2};
            const signin::SessionId asker = askers[pick(askers.size())];
            // An AI with an ask not yet answered (open, or its value held) is refused before any request is
            // made (SignInHub::ask_secret, SecretDesk::waiting), which the model leaves out: the walk asks only from an
            // asker with none waiting.
            if (asker != 0 && w.hub->secrets().waiting(asker)) {
                continue;
            }
            op = "ask";
            // Each ask past the hub's limit for an asker (kSecretAsksPerWindow a minute) apart, so the walk never
            // meets it.
            w.now += signin::kSecretAskWindowMs / signin::kSecretAsksPerWindow + 1;
            const std::string acct = kAccts[pick(kAccts.size())];
            const std::uint64_t id = w.nextId();
            const std::string refused = w.hub->ask_secret(signin::SecretAsker{asker, id, std::string()}, acct, kWhat,
                                                          "the walk asks");
            if (!refused.empty()) {
                fail("an ask was refused: " + refused);
            }
            if (w.nextId() != id + 1) {
                fail("an ask did not mint request " + std::to_string(id));
            }
            w.req[id] = Req{"open", acct, w.askerNames.at(asker)};
            fields = "asker |-> " + q(w.askerNames.at(asker)) + ", acct |-> " + q(acct);
        } else if (choice < 400) {
            if (!c.conn || !w.sync(c)) {
                continue;
            }
            op = "sync";
            fields = "c |-> " + q(c.name);
        } else if (choice < 520) {
            if (c.prompt.showing() == nullptr || !c.prompt.typed().empty()) {
                continue;
            }
            op = "type";
            // Now and then a paste not of the shape of a token (b1), which the server refuses and asks again.
            const std::size_t v = pick(5) == 0 ? 2 : pick(2);
            // A paste may bring a line break or spaces at its ends, which the dialog cuts at Enter: the field holds
            // what was pasted, and the model's dialog the value it carries.
            const char* pads[] = {"", " ", "\n", "\r\n"};
            c.prompt.type(kValues[v] + pads[pick(4)]);
            fields = "c |-> " + q(c.name) + ", v |-> " + val(kTokens[v]);
        } else if (choice < 640) {
            const signin::SecretRequest* r = c.prompt.showing();
            if (r == nullptr || c.prompt.typed().empty() ||
                    w.inFlight(r->id, true, tokenOf(c.prompt.typed().bytes()))) {
                continue;
            }
            op = "submit";
            const std::string token = tokenOf(c.prompt.typed().bytes());
            signin::PrivateAction a;
            a.kind = signin::PrivateActionKind::SecretAnswer;
            if (!c.prompt.submit(&a.request, &a.secret)) {
                fail("a typed dialog did not submit");
            }
            if (tokenOf(a.secret.bytes()) != token) {
                fail("the value sent is not the value typed");
            }
            w.send(std::move(a), token);
            fields = "c |-> " + q(c.name);
        } else if (choice < 680) {
            const signin::SecretRequest* r = c.prompt.showing();
            if (r == nullptr || w.inFlight(r->id, false, "")) {
                continue;
            }
            op = "cancel";
            signin::PrivateAction a;
            a.kind = signin::PrivateActionKind::SecretCancel;
            c.prompt.cancel(&a.request);
            w.send(std::move(a), kNone);
            fields = "c |-> " + q(c.name);
        } else if (choice < 690) {
            if (!c.conn) {
                continue;
            }
            op = "disconnect";
            c.conn = false;
            c.prompt.lost();
            fields = "c |-> " + q(c.name);
        } else if (choice < 700) {
            if (c.conn) {
                continue;
            }
            op = "connect";
            c.conn = true;
            fields = "c |-> " + q(c.name);
        } else if (choice < 930) {
            if (w.up.empty()) {
                continue;
            }
            op = "receive";
            const std::size_t i = pick(w.up.size());
            Flight m = std::move(w.up[i]);
            w.up.erase(w.up.begin() + static_cast<std::ptrdiff_t>(i));
            signin::PrivateAction action;
            if (!signin::decode_action(m.wire.data(), m.wire.size(), action)) {
                fail("an action in flight did not read back");
            }
            const std::optional<signin::SecretState> before = w.hub->secrets().stateOf(m.id);
            const bool wasOpen = before == signin::SecretState::Open;
            const std::size_t writes = w.keeper.writes;
            clean(w.hub->act("tokwalk", action), "the hub's reason");
            // A value of the right shape the code took (its request open, or expired and still the newest of its
            // account, now stored or holding): the model's taken, and while holding its held.
            const std::optional<signin::SecretState> after = w.hub->secrets().stateOf(m.id);
            if (m.secret && m.token != "b1" && (wasOpen || before == signin::SecretState::Expired) &&
                    (after == signin::SecretState::Stored || after == signin::SecretState::Holding)) {
                w.taken[m.id] = m.token;
                if (after == signin::SecretState::Holding) {
                    w.heldTok[m.id] = m.token;
                }
            }
            if (faulty == "store-late" && !wasOpen && before != signin::SecretState::Expired && m.secret) {
                std::string ignored;
                w.keeper.keep(w.req[m.id].acct, kWhat, action.secret, &ignored);
                ++faults;
            }
            w.stores[m.id] += w.keeper.writes - writes;
            fields = "m |-> " + Walk::flight(m);
        } else if (choice < 950) {
            const std::optional<std::uint64_t> due = w.hub->secrets().deadline();
            if (!due) {
                continue;
            }
            op = "timeout";
            std::uint64_t oldest = 0;
            for (const signin::SecretRequest& r : w.hub->secrets().open()) {
                if (oldest == 0 || r.id < oldest) {
                    oldest = r.id;
                }
            }
            w.now = std::max(w.now, *due);
            w.hub->expire_secrets();
            fields = "id |-> " + std::to_string(oldest);
        } else if (choice >= 956 && choice < 980) {
            // A held value written again, at its retry time: never past a request's deadline, so that the walk's
            // clock never expires two requests in one step.
            const std::optional<std::uint64_t> due = w.hub->secrets().retryAt();
            const std::optional<std::uint64_t> deadline = w.hub->secrets().deadline();
            if (!due || (deadline && *due > *deadline)) {
                continue;
            }
            op = "retry";
            w.now = std::max(w.now, *due);
            const std::size_t writes = w.keeper.writes;
            w.hub->retry_secrets();
            if (w.logged.size() != 1) {
                fail("a retry logged " + std::to_string(w.logged.size()) + " lines");
            }
            const std::uint64_t id = w.logged[0].id;
            w.stores[id] += w.keeper.writes - writes;
            fields = "id |-> " + std::to_string(id);
        } else if (choice >= 980 && choice < 990) {
            if (w.keeper.failing || w.failures >= kMaxFailures) {
                continue;
            }
            op = "diskfail";
            w.keeper.failing = true;
            ++w.failures;
        } else if (choice >= 990) {
            if (!w.keeper.failing) {
                continue;
            }
            op = "diskheal";
            w.keeper.failing = false;
        } else if (choice >= 953 && choice < 956) {
            // An account's login retired (Secrets.tla Retire): the registry gives it an email, so that it signs in in
            // the browser (SignInHub::retire_paste, SecretDesk::retireLogin), then takes the email away again, which retires
            // nothing, so that the walk asks for it as before.
            op = "retire";
            const std::string acct = kAccts[pick(kAccts.size())];
            std::set<std::uint64_t> holding;
            for (const signin::SecretRequest& r : w.hub->secrets().holding()) {
                if (r.account == acct) {
                    holding.insert(r.id);
                }
            }
            w.verified = acct;
            w.hub->retire_paste(acct);
            w.verified.clear();
            for (std::uint64_t id : holding) {
                if (w.hub->secrets().stateOf(id) != signin::SecretState::Refused) {
                    fail("a held value of a retired login is still held");
                }
                w.retired.insert(id);
            }
            if (faulty == "retire-silent" && !w.notes.empty()) {
                w.notes.clear();     // nothing said in the askers' sessions
                ++faults;
            }
            fields = "acct |-> " + q(acct);
        } else {
            // A restart now and then, after the first third, so that most requests run their course first.
            if (w.restarts >= kMaxRestarts || choice >= 956 || step < steps / 3) {
                continue;
            }
            op = "restart";
            for (const auto& entry : w.req) {
                if (w.hub->secrets().stateOf(entry.first) == signin::SecretState::Holding) {
                    w.lost.insert(entry.first);
                }
            }
            w.hub->drop_secrets();
            w.take();  // the dropped requests, while the old hub still reports them
            const std::vector<std::string> lines = w.log;
            w.start();
            ++w.restarts;
            w.log = lines;
            records.push_back("[op |-> \"restart\", " + w.record() + "]");
            ++taken[op];
            continue;
        }
        const bool echo = faulty == "echo" && op == "receive" &&
            std::any_of(w.logged.begin(), w.logged.end(),
                        [](const signin::SecretLog& l) { return l.event.rfind("stored", 0) == 0; });
        if (echo) {
            ++faults;
        }
        w.take();
        records.push_back("[op |-> " + q(op) + (fields.empty() ? "" : ", " + fields) + ", " + w.record() + "]");
        ++taken[op];
    }

    std::ofstream out(args[2]);
    out << "---- MODULE SecretsTraceData ----\n"
           "\\* Written by app/signin/tests/secrets_walk: seed " << args[0] << ", " << steps << " steps"
        << (faulty.empty() ? std::string() : ", faulty " + faulty) << ".\n"
        << "EXTENDS TLC\n"
        << "CONSTANTS v1, v2, b1\n"
        << "TraceClients == {\"c1\", \"c2\"}\n"
        << "TraceAccounts == {\"a1\", \"a2\"}\n"
        << "TraceAskers == {\"nexus\", \"s1\", \"s2\"}\n"
        << "TraceValues == {v1, v2, b1}\n"
        << "TraceBadValues == {b1}\n"
        << "TraceMaxRequests == " << kMaxRequests << "\n"
        << "TraceMaxRestarts == " << kMaxRestarts << "\n"
        << "TraceMaxFailures == " << kMaxFailures << "\n"
        << "Trace == <<\n";
    for (std::size_t i = 0; i < records.size(); ++i) {
        out << "  " << records[i] << (i + 1 < records.size() ? ",\n" : "\n");
    }
    out << ">>\n====\n";
    if (!out) {
        std::fprintf(stderr, "secrets_walk: could not write %s\n", args[2].c_str());
        return 1;
    }
    std::string coverage;
    for (const auto& [name, n] : taken) {
        coverage += " " + name + "=" + std::to_string(n);
    }
    std::printf("secrets_walk: records %zu; taken:%s%s\n", records.size(), coverage.c_str(),
                faulty.empty() ? "" : (", " + std::to_string(faults) + " faults played").c_str());
    if (!faulty.empty() && faults == 0) {
        std::fprintf(stderr, "secrets_walk: the faulty walk never hit its fault; try more steps\n");
        return 1;
    }
    return 0;
}
