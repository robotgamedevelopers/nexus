// The server's rules around the two desks (signin_hub.h), as v1.0.80's hub has them (src/sync/hub.cpp :4089-5130;
// v1's tests: tests/server/secrets_test.cpp hub and leak, tests/server/signin_test.cpp hub, hub_switch, hub_late,
// hub_older, hub_restart_no_card, hub_select_no_card, paste_hub, codex_device_hub). No time, no files, no processes.

#include "leak_scan.h"
#include "private_state.h"
#include "signin_hub.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::signin;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

const std::string kValue = "fakeQm8vTrXw" + std::string(64, 'z');
const std::string kState = "fakeStQm8vTrXw4kGdHbN2pL7cJ9sZ1aE6";
const std::string kCode = "fakeCoPw3kGdHbX5rT8yU2iO4mN7qW1eR9";
const std::string kUrl = "https://claude.com/cai/oauth/authorize?code=true&client_id=fake-client&response_type=code"
                         "&redirect_uri=http%3A%2F%2Flocalhost%3A54545%2Fcallback&state=" + kState;
const std::string kLogin = "sk-ant-oat01-fakeTkZq8wX3cV6bN9mA2sD5fG7hJ1kL4pO0iU" + std::string(55, 'q') + "AA";
const std::string kGoogle = "https://accounts.google.com/o/oauth2/auth?client_id=fake-client&state=" + kState;
const std::string kPasted = "4/0AfakePqZ8wX3cV6bN9mA2sD5fG7hJ1kL4pO0iUyTrEwQ";

const char* const kOne = "windowOne";
const char* const kTwo = "windowTwo";

struct Keeper : SecretKeeper {
    std::map<std::string, std::string> files;
    std::map<std::string, std::string> vault;
    bool fail = false;
    Kept keep(const std::string& account, const std::string& what, const SecretValue& value, std::string* why) override {
        if (fail) {
            *why = "the disk is full";
            return Kept::Failed;
        }
        files[account + "/" + what] = value.bytes();
        return Kept::Durable;
    }
    bool supportsVault() const override { return true; }
    Kept keepVault(const std::string& ai, const std::string& account, const std::string& name, const SecretValue& value,
                   std::string*) override {
        vault[ai + "/" + account + "/" + name] = value.bytes();
        return Kept::Durable;
    }
};

// A server: AI f on a1 (claude), a2 (claude), g1 (antigravity), c1 (codex) and v1 (claude with an email), its session 1
// on a1; AI g on a2 alone, its session 2. a9 is linked to nobody. Everything the hub says is kept, and searched.
struct Server {
    Keeper keeper;
    std::map<std::string, std::uint64_t> ids;
    std::map<SessionId, HubSession> sessions{{1, {"f", "a1", false}}, {2, {"g", "a2", false}}};
    std::vector<SecretReply> replies;
    std::vector<std::string> lines;
    std::vector<std::string> told;
    std::vector<std::string> signed_in;
    std::vector<std::string> moved;
    std::vector<std::string> started, stopped, replayed;
    std::vector<std::string> codes;
    std::map<std::string, bool> probe;
    bool takers = true;
    bool browser = true;
    bool mints = true;
    std::uint64_t now = 1000;
    std::unique_ptr<SignInHub> hub;

    explicit Server(bool runner = true) { start(runner); }

    void start(bool runner) {
        SignInHub::Env env;
        env.mint = [this](const std::string& sequence, std::string* why) -> std::optional<std::uint64_t> {
            if (!mints) {
                *why = "the store refused";
                return std::nullopt;
            }
            return ++ids[sequence];
        };
        env.accounts = [] {
            return std::vector<HubAccount>{{"a1", "claude", ""},    {"a2", "claude", ""}, {"g1", "antigravity", ""},
                                           {"c1", "codex", ""},     {"a9", "claude", ""}, {"v1", "claude", "pat@example.com"},
                                           {"o1", "other", ""}};
        };
        env.linked = [](const std::string& ai, const std::string& a) {
            return ai == "f" ? a != "a9" : ai == "g" && a == "a2";
        };
        env.session = [this](SessionId id) {
            const auto it = sessions.find(id);
            return it == sessions.end() ? std::nullopt : std::optional<HubSession>(it->second);
        };
        env.sessions_on = [this](const std::string& a) {
            std::vector<SessionId> out;
            for (const auto& [id, s] : sessions) {
                if (s.account == a) out.push_back(id);
            }
            return out;
        };
        env.switch_account = [this](SessionId id, const std::string& a) {
            sessions[id].account = a;
            moved.push_back(std::to_string(id) + ">" + a);
        };
        env.probe = [this](const std::string& a) { return probe[a]; };
        env.signed_in = [this](const std::string& a) { signed_in.push_back(a); };
        env.tell = [this](SessionId id, const std::string& words, const std::vector<std::string>& args) {
            std::string line = std::to_string(id) + " " + words;
            for (const std::string& a : args) line += " " + a;
            told.push_back(line);
        };
        env.answered = [this](const SecretReply& r) { replies.push_back(r); };
        env.log = [this](const std::string& l) { lines.push_back(l); };
        env.takers = [this] { return takers; };
        env.now_ms = [this] { return now; };
        hub = std::make_unique<SignInHub>(std::move(env), &keeper);
        if (!runner) return;
        SignInHub::Runner r;
        r.start = [this](std::uint64_t id, const std::string& a, bool device) {
            started.push_back(a + "#" + std::to_string(id) + (device ? " device" : ""));
        };
        r.stop = [this](const std::string& a) { stopped.push_back(a); };
        r.replay = [this](std::uint64_t, const std::string& a, const SignInTarget& t, const SecretValue& q) {
            replayed.push_back(a + " " + std::to_string(t.port) + t.path + " " + q.bytes());
        };
        r.code = [this](std::uint64_t, const std::string& a, const SecretValue& c) { codes.push_back(a + " " + c.bytes()); };
        r.takers = [this] { return browser; };
        hub->set_runner(std::move(r), "studio");
    }

    // Everything but a value's own way (the files, the runner's replay and code) is searched for every made-up value.
    void clean() const {
        const nexus::test::LeakScan scans[] = {
            nexus::test::LeakScan(kValue, "a1"), nexus::test::LeakScan(kState), nexus::test::LeakScan(kCode),
            nexus::test::LeakScan(kLogin, "a1"), nexus::test::LeakScan(kPasted, "g1")};
        std::vector<std::string> all = lines;
        all.insert(all.end(), told.begin(), told.end());
        for (const SecretReply& r : replies) all.push_back(r.account + " " + r.what + " " + r.reason);
        for (const std::string& l : all) {
            for (const auto& s : scans) CHECK(s.find(l).empty());
        }
    }
};

PrivateAction act(PrivateActionKind kind, std::uint64_t request, const std::string& value = std::string()) {
    PrivateAction a;
    a.num = 1;
    a.kind = kind;
    a.request = request;
    if (!value.empty()) a.secret = SecretValue(value);
    return a;
}

PrivateAction claim(SessionId session, const std::string& account, std::uint64_t id = 0) {
    PrivateAction a = act(PrivateActionKind::SignInClaim, id);
    a.session = session;
    a.account = account;
    return a;
}

const SignInOffer* offer(const PrivateState& s, const std::string& account) {
    for (const SignInOffer& o : s.offers) {
        if (o.account == account) return &o;
    }
    return nullptr;
}

// An AI's ask, its answer, its cancel, and who may ask for what.
void asks() {
    Server s(false);
    const SecretAsker f{1, 7, "somebody else"};
    CHECK(s.hub->ask_secret(f, "a1", "oauth-token", "to sign in").empty());
    PrivateState w = s.hub->state_for(kOne);
    // The card's name is the session's own AI, whatever the ask said of itself.
    CHECK(w.requests.size() == 1 && w.requests[0].askerName == "f" && w.requests[0].why == "to sign in" &&
          w.requests[0].own.empty());
    CHECK(s.replies.empty());
    // One open ask per asker; the refusal is an answer like any other, and mints nothing.
    CHECK(s.hub->ask_secret(f, "a2", "oauth-token", "again").empty());
    CHECK(s.replies.size() == 1 && s.replies[0].id == 0 && s.replies[0].reason == reason::kBusy);
    CHECK(s.hub->act(kOne, act(PrivateActionKind::SecretAnswer, w.requests[0].id, kValue)).empty());
    CHECK(s.keeper.files["a1/oauth-token"] == kValue && s.replies.size() == 2 && s.replies[1].stored);
    CHECK(s.hub->state_for(kOne).requests.empty() && s.signed_in == std::vector<std::string>{"a1"});
    // A second window's answer to the same request is late, and changes nothing.
    CHECK(s.hub->act(kTwo, act(PrivateActionKind::SecretAnswer, w.requests[0].id, "another-made-up")).empty());
    CHECK(s.keeper.files["a1/oauth-token"] == kValue && s.replies.size() == 2);

    // Who may ask, and for what.
    const SecretAsker g{2, 1, "g"};
    CHECK(s.hub->ask_secret(g, "a1", "oauth-token", "") == refusal::kNotLinked);
    CHECK(s.hub->ask_secret(SecretAsker{1, 1, "f"}, "a9", "oauth-token", "") == refusal::kNotLinked);
    CHECK(s.hub->ask_secret(SecretAsker{77, 1, "f"}, "a1", "oauth-token", "") == refusal::kNoSession);
    CHECK(s.hub->ask_secret(g, "nobody", "oauth-token", "") == refusal::kNoAccount);
    CHECK(s.hub->ask_secret(g, "a2\nforged: line", "oauth-token", "") == refusal::kBadName);
    CHECK(s.hub->ask_secret(f, "o1", "oauth-token", "") == refusal::kNoSuchFile);
    CHECK(s.hub->ask_secret(f, "a2", "id_rsa", "") == refusal::kNoSuchFile);
    CHECK(s.hub->ask_secret(f, "a2", "oauth-token", "two\nlines") == refusal::kBadReason);
    // An account with an email signs in in the browser, which proves whose it is: never by a paste.
    CHECK(s.hub->ask_secret(f, "v1", "oauth-token", "") == refusal::kVerifiedSignIn);

    // Five a minute, then busy at once.
    s.now += 2 * kSecretAskWindowMs;
    s.replies.clear();
    for (std::size_t i = 0; i < kSecretAsksPerWindow; ++i) {
        CHECK(s.hub->ask_secret(g, "a2", "oauth-token", "").empty());
        const PrivateState st = s.hub->state_for(kOne);
        CHECK(st.requests.size() == 1);
        if (!st.requests.empty()) s.hub->act(kOne, act(PrivateActionKind::SecretCancel, st.requests[0].id));
    }
    CHECK(s.replies.size() == kSecretAsksPerWindow && s.replies.back().reason == reason::kCancelled);
    CHECK(s.hub->ask_secret(g, "a2", "oauth-token", "").empty());
    CHECK(s.replies.back().id == 0 && s.replies.back().reason == reason::kBusy && s.hub->state_for(kOne).requests.empty());

    // No window that can show a card: refused at once.
    s.now += 2 * kSecretAskWindowMs;
    s.takers = false;
    CHECK(s.hub->ask_secret(g, "a2", "oauth-token", "").empty() && s.replies.back().reason == reason::kNoClient);
    // An id that could not be kept makes no request.
    s.takers = true;
    s.mints = false;
    CHECK(s.hub->ask_secret(g, "a2", "oauth-token", "") == refusal::kNoId && s.hub->state_for(kOne).requests.empty());
    s.clean();
}

// A named entry of the AI's own vault: the AI and the account are the session's, never the ask's.
void vault() {
    Server s(false);
    CHECK(s.hub->ask_vault_secret(SecretAsker{2, 1, "f"}, "EXAMPLE_KEY", false).empty());
    const PrivateState w = s.hub->state_for(kOne);
    CHECK(w.requests.size() == 1 && w.requests[0].own == own_words::kVaultEntry && w.requests[0].askerName == "g" &&
          w.requests[0].account == "a2" && w.requests[0].what == "EXAMPLE_KEY");
    s.hub->act(kOne, act(PrivateActionKind::SecretAnswer, w.requests[0].id, kValue));
    CHECK(s.keeper.vault.size() == 1 && s.keeper.vault["g/a2/EXAMPLE_KEY"] == kValue && s.keeper.files.empty());
    CHECK(s.signed_in.empty());
    CHECK(s.hub->ask_vault_secret(SecretAsker{2, 2, "g"}, "../UP", false) == refusal::kBadName);
    // A sub-agent's ask says that it is one.
    CHECK(s.hub->ask_vault_secret(SecretAsker{2, 3, "g"}, "OTHER_KEY", /*by_child=*/true).empty());
    const PrivateState c = s.hub->state_for(kOne);
    CHECK(c.requests.size() == 1 && c.requests[0].own == own_words::kVaultEntryChild);
    s.hub->act(kOne, act(PrivateActionKind::SecretAnswer, c.requests[0].id, kValue));
    CHECK(s.hub->ask_vault_secret(SecretAsker{0, 2, "g"}, "EXAMPLE_KEY", false) == refusal::kNoSession);
    s.clean();
}

// nexus's own ask for a login: in its own words, asked again after a paste of the wrong shape, and what the person
// gave that was dropped is said to them, once.
void own_ask() {
    Server s(false);
    s.hub->report_signed_in("a1", false);
    PrivateState w = s.hub->state_for(kOne);
    CHECK(w.requests.size() == 1 && w.requests[0].asker == 0 && w.requests[0].own == own_words::kLoginMissing);
    s.hub->act(kOne, act(PrivateActionKind::SecretAnswer, w.requests[0].id, "two words"));
    CHECK(s.keeper.files.empty() && s.hub->state_for(kOne).requests.empty() && s.hub->reask_pending());
    CHECK(s.hub->wake_at() == std::optional<std::uint64_t>(0));
    s.hub->tick();
    w = s.hub->state_for(kOne);
    CHECK(w.requests.size() == 1 && w.requests[0].own == own_words::kNotOneToken);
    // A full disk: held and written again, its asker told nothing until it is durable.
    s.keeper.fail = true;
    s.hub->act(kOne, act(PrivateActionKind::SecretAnswer, w.requests[0].id, kValue));
    CHECK(s.keeper.files.empty() && s.signed_in.empty() && s.hub->secrets().holding().size() == 1);
    s.keeper.fail = false;
    s.now += kSecretRetryFirstMs;
    s.hub->tick();
    CHECK(s.keeper.files["a1/oauth-token"] == kValue && s.signed_in == std::vector<std::string>{"a1"});

    // An AI's paste of the wrong shape is said in its session.
    CHECK(s.hub->ask_secret(SecretAsker{1, 3, "f"}, "a2", "oauth-token", "").empty());
    s.hub->act(kOne, act(PrivateActionKind::SecretAnswer, s.hub->state_for(kOne).requests[0].id, "two words"));
    CHECK(s.told == std::vector<std::string>{"1 secret_dropped 3 a2 oauth-token not-one-token"});
    s.clean();
}

// A browser sign-in through one window: needed, claimed, its page to its holder alone, its callback, the login.
void sign_in() {
    Server s;
    s.hub->report_signed_in("a1", false);
    PrivateState one = s.hub->state_for(kOne);
    CHECK(offer(one, "a1") && offer(one, "a1")->opener.empty() && one.requests.empty() && s.started.empty());
    CHECK(s.hub->act(kOne, claim(1, "a1")).empty());
    CHECK(s.started == std::vector<std::string>{"a1#1"});
    s.hub->sign_in_url("a1", 1, SecretValue(kUrl));
    one = s.hub->state_for(kOne);
    PrivateState two = s.hub->state_for(kTwo);
    CHECK(offer(one, "a1")->opener == kOne && offer(one, "a1")->url.bytes() == kUrl);
    CHECK(offer(two, "a1")->opener == kSignInHeldBy && offer(two, "a1")->url.empty());
    // A state nobody is named in carries no URL either.
    CHECK(offer(s.hub->state_for(""), "a1")->url.empty());
    // Another window speaks for a flow it does not hold: nothing of it is used.
    s.hub->act(kTwo, act(PrivateActionKind::SignInOpened, 1));
    s.hub->act(kTwo, act(PrivateActionKind::SignInCallback, 1, "code=" + kCode + "&state=" + kState));
    s.hub->act(kTwo, act(PrivateActionKind::SignInCancel, 1));
    CHECK(s.replayed.empty() && s.stopped.empty());
    s.hub->act(kOne, act(PrivateActionKind::SignInOpened, 1));
    s.hub->act(kOne, act(PrivateActionKind::SignInCallback, 1, "code=" + kCode + "&state=wrong"));
    CHECK(s.replayed.empty());
    s.hub->act(kOne, act(PrivateActionKind::SignInCallback, 1, "code=" + kCode + "&state=" + kState));
    CHECK(s.replayed == std::vector<std::string>{"a1 54545/callback code=" + kCode + "&state=" + kState});
    s.hub->sign_in_printed("a1", SecretValue(kLogin));
    CHECK(s.keeper.files["a1/oauth-token"] == kLogin && s.signed_in == std::vector<std::string>{"a1"});
    CHECK(s.hub->state_for(kOne).offers.empty() && s.hub->signed_in().count("a1") == 1);
    s.clean();
}

// The window that holds a flow goes: another takes it over, and nothing starts again.
void window_goes() {
    Server s;
    s.hub->report_signed_in("a1", false);
    s.hub->act(kOne, claim(1, "a1"));
    s.hub->sign_in_url("a1", 1, SecretValue(kUrl));
    s.hub->act(kOne, act(PrivateActionKind::SignInOpened, 1));
    s.hub->window_gone(kOne);
    CHECK(offer(s.hub->state_for(kTwo), "a1")->opener.empty() && s.stopped.empty());
    CHECK(s.hub->act(kTwo, claim(1, "a1", 1)).empty() && s.started.size() == 1);
    const PrivateState two = s.hub->state_for(kTwo);
    CHECK(offer(two, "a1")->url.bytes() == kUrl);
    s.clean();
}

// The card's claim is checked against what is so when it arrives.
void claims_checked() {
    Server s;
    CHECK(s.hub->act(kOne, claim(1, "a9")) == act_refusal::kSessionChanged);     // not this AI's
    CHECK(s.hub->act(kOne, claim(2, "a1")) == act_refusal::kSessionChanged);     // another AI's session
    CHECK(s.hub->act(kOne, claim(55, "a1")) == act_refusal::kSessionChanged);    // no such session
    CHECK(s.hub->act(kOne, claim(1, "a1", 99)) == act_refusal::kOfferChanged);   // a flow that is not there
    CHECK(s.hub->act(kOne, claim(1, "g1")) == act_refusal::kCannotPaste);        // this window takes no pasted code
    CHECK(s.started.empty());
    // A server that signs nobody in says so.
    Server none(false);
    CHECK(none.hub->act(kOne, claim(1, "a1")) == refusal::kNoSignIn);
    s.clean();
}

// The person signs in to another of the AI's accounts from a session: the session moves once that is done, and stays,
// told why, when it is not.
void switches() {
    Server s;
    s.hub->report_signed_in("a2", false);
    CHECK(s.hub->act(kOne, claim(1, "a2")).empty() && s.sessions[1].account == "a1");
    s.hub->sign_in_printed("a2", SecretValue(kLogin));
    CHECK(s.moved == std::vector<std::string>{"1>a2"});
    // Signed in already: it moves at once.
    s.sessions[1].account = "a1";
    CHECK(s.hub->act(kOne, claim(1, "a2")).empty() && s.moved.size() == 2 && s.started.size() == 1);
    // One that ends without a login.
    s.hub->report_signed_in("a2", false);
    s.sessions[1].account = "a1";
    CHECK(s.hub->act(kOne, claim(1, "a2")).empty());
    s.hub->sign_in_exited("a2", s.ids[kSignInIdsClient], "it exited 1");
    CHECK(s.sessions[1].account == "a1" && s.told == std::vector<std::string>{"1 switch_not_made a2 a1"});
    CHECK(offer(s.hub->state_for(kOne), "a2") != nullptr);      // offered again
    // Enrolling an account of the AI's leaves the session where it is.
    PrivateAction own = claim(1, "a2");
    own.ai = "f";
    CHECK(s.hub->act(kOne, own).empty());
    s.moved.clear();
    s.hub->sign_in_printed("a2", SecretValue(kLogin));
    CHECK(s.moved.empty() && s.signed_in.back() == "a2");
    s.clean();
}

// A code the vendor's page shows, pasted into the window that holds the flow (Antigravity), and why another is refused.
void pasted_code() {
    Server s;
    s.hub->report_signed_in("g1", false);
    PrivateAction c = claim(1, "g1");
    s.sessions[1].account = "g1";
    c.pastes_code = true;
    CHECK(s.hub->act(kOne, c).empty() && s.started.size() == 1);
    s.hub->sign_in_url("g1", 1, SecretValue(kGoogle));
    PrivateAction code = act(PrivateActionKind::SignInCode, 1, kPasted);
    CHECK(s.hub->act(kOne, code) == code_refusal::kNotYet);
    s.hub->sign_in_code_wanted("g1", 1);
    CHECK(offer(s.hub->state_for(kOne), "g1")->codeWanted && !offer(s.hub->state_for(kTwo), "g1")->codeWanted);
    CHECK(s.hub->act(kTwo, code) == code_refusal::kOtherWindow);
    CHECK(s.hub->act(kOne, act(PrivateActionKind::SignInCode, 1, "two words")) == code_refusal::kNotACode);
    CHECK(s.codes.empty());
    CHECK(s.hub->act(kOne, code).empty() && s.codes == std::vector<std::string>{"g1 " + kPasted});
    CHECK(s.hub->act(kOne, code) == code_refusal::kSentAlready);
    CHECK(s.hub->act(kOne, act(PrivateActionKind::SignInCode, 9, kPasted)) == code_refusal::kNoneWaiting);
    s.clean();
}

// A Codex sign-in from a window off the server's machine runs its device flow; one on it does not.
void device() {
    Server s;
    s.sessions[1].account = "c1";
    s.hub->report_signed_in("c1", false);
    PrivateAction c = claim(1, "c1");
    c.off_machine = true;
    CHECK(s.hub->act(kOne, c).empty() && s.started == std::vector<std::string>{"c1#1 device"});
    s.hub->act(kOne, act(PrivateActionKind::SignInCancel, 1));
    CHECK(s.stopped == std::vector<std::string>{"c1"});
    s.hub->sign_in_exited("c1", 1, "it was stopped");
    CHECK(s.hub->act(kOne, claim(1, "c1")).empty() && s.started.back() == "c1#2");
    s.clean();
}

// The provider's word is asked before an enrolment is believed.
void enrolled() {
    Server s;
    s.sessions[1].account = "c1";
    s.hub->report_signed_in("c1", false);
    s.hub->act(kOne, claim(1, "c1"));
    s.hub->sign_in_enrolled("c1", "codex", 1);
    CHECK(s.signed_in.empty() && s.hub->signed_in().count("c1") == 0 && offer(s.hub->state_for(kOne), "c1"));
    s.hub->act(kOne, claim(1, "c1"));
    s.probe["c1"] = true;
    s.hub->sign_in_enrolled("c1", "claude", 2);     // another provider's word is no word
    s.hub->sign_in_enrolled("c1", "codex", 1);      // nor an ended flow's
    CHECK(s.signed_in.empty());
    s.hub->sign_in_enrolled("c1", "codex", 2);
    CHECK(s.signed_in == std::vector<std::string>{"c1"} && s.hub->state_for(kOne).offers.empty());
    // An account with an email is signed in only when the login is there.
    s.hub->report_signed_in("v1", true);
    CHECK(s.hub->signed_in().count("v1") == 0);
    s.probe["v1"] = true;
    s.hub->report_signed_in("v1", true);
    CHECK(s.hub->signed_in().count("v1") == 1);
    s.clean();
}

// Nothing is asked for an account no provider refused: not at a start, not at a restart, not at the person's choice.
void no_card_unasked() {
    Server s;
    CHECK(s.hub->state_for(kOne).offers.empty());
    s.hub->account_chosen("a1");
    CHECK(s.hub->state_for(kOne).offers.empty());
    s.hub->report_signed_in("a1", false);
    CHECK(offer(s.hub->state_for(kOne), "a1"));
    s.hub->drop();
    s.start(true);
    CHECK(s.hub->state_for(kOne).offers.empty());
    // Refused again, its new flow has a new id: ids are never used twice.
    s.hub->report_signed_in("a1", false);
    CHECK(offer(s.hub->state_for(kOne), "a1")->id == 2);
    s.clean();
}

// No linked window signs in in the browser: a paste is asked for instead, and never for an account with an email.
void older_windows() {
    Server s;
    s.hub->report_signed_in("a1", false);
    s.hub->report_signed_in("v1", false);
    s.browser = false;
    s.hub->windows_changed();
    const PrivateState w = s.hub->state_for(kOne);
    CHECK(w.requests.size() == 1 && w.requests[0].account == "a1" && w.requests[0].own == own_words::kWindowTooOld);
    CHECK(w.offers.size() == 1 && w.offers[0].account == "v1");
    s.clean();
}

// A flow not finished in its time ends, its process told to end, and a login it prints late is kept all the same.
void late() {
    Server s;
    s.hub->report_signed_in("a1", false);
    s.hub->act(kOne, claim(1, "a1"));
    const auto at = s.hub->wake_at();
    CHECK(at == std::optional<std::uint64_t>(1000 + kSignInDeadlineMs));
    s.now = *at;
    s.hub->tick();
    CHECK(s.stopped == std::vector<std::string>{"a1"});
    s.hub->sign_in_printed("a1", SecretValue(kLogin));
    CHECK(s.keeper.files["a1/oauth-token"] == kLogin && s.signed_in == std::vector<std::string>{"a1"});
    CHECK(s.hub->state_for(kOne).offers.empty());
    // Two logins caught while no id can be kept are both kept: neither takes the other's place.
    s.mints = false;
    s.keeper.fail = true;
    s.hub->sign_in_printed("a1", SecretValue(kLogin));
    s.hub->sign_in_printed("a2", SecretValue(kLogin));
    CHECK(s.hub->secrets().holding().size() == 2);
    s.clean();
}

// An account given an email: its paste ends, said to who asked and to the person whose value is dropped.
void retired() {
    Server s(false);
    CHECK(s.hub->ask_secret(SecretAsker{1, 1, "f"}, "a1", "oauth-token", "").empty());
    s.hub->retire_paste("a1");
    CHECK(s.hub->state_for(kOne).requests.empty() && s.replies.size() == 1 && s.replies[0].reason == reason::kCancelled);
    CHECK(s.told.size() == 1);
    s.clean();
}

// The bytes: a state and an action read back as they were, and nothing malformed is taken.
void codec() {
    PrivateState st;
    st.self = kOne;
    st.requests.push_back(SecretRequest{3, "a1", "oauth-token", 4, "f", "a reason", own_words::kVaultEntry});
    SignInOffer o;
    o.id = 9;
    o.account = "a1";
    o.provider = "claude";
    o.opener = kOne;
    o.host = "studio";
    o.url = SecretValue(kUrl);
    o.codeWanted = true;
    o.cancelSupported = true;
    o.pasteUrl = SecretValue("https://claude.ai/oauth/authorize?z");
    st.offers.push_back(o);
    const PrivateBytes b = encode_state(st);
    PrivateState got;
    CHECK(decode_state(b.data(), b.size(), got));
    CHECK(got.self == st.self && got.requests == st.requests && got.offers == st.offers);
    for (std::size_t n = 0; n < b.size(); ++n) CHECK(!decode_state(b.data(), n, got) && got.offers.empty());
    PrivateAction a = act(PrivateActionKind::SignInCode, 5, kPasted);
    a.num = 12;
    a.session = 6;
    a.account = "g1";
    a.ai = "f";
    a.pastes_code = true;
    a.off_machine = true;
    const PrivateBytes e = encode_action(a);
    PrivateAction back;
    CHECK(decode_action(e.data(), e.size(), back));
    CHECK(back.num == 12 && back.kind == a.kind && back.request == 5 && back.session == 6 && back.account == "g1" &&
          back.ai == "f" && back.pastes_code && back.off_machine && back.secret == a.secret);
    for (std::size_t n = 0; n < e.size(); ++n) CHECK(!decode_action(e.data(), n, back) && back.secret.empty());
    std::vector<std::uint8_t> more(e.data(), e.data() + e.size());
    more.push_back(0);
    CHECK(!decode_action(more.data(), more.size(), back));
    more.pop_back();
    more[9] = 0;    // no such kind
    CHECK(!decode_action(more.data(), more.size(), back));
    // A list's length past what follows it allocates nothing and is refused.
    PrivateBytes lie(64);
    lie.u8(1);
    lie.text(kOne);
    lie.u32(0xFFFFFFFFu);
    CHECK(!decode_state(lie.data(), lie.size(), got));
    // A buffer never grows: what does not fit is not put.
    PrivateBytes small(4);
    CHECK(small.u32(1) && !small.u8(1) && small.size() == 4);
    CHECK(nexus::test::LeakScan(kPasted).find(describe(a)).empty());
}

// v1 Hub::signInEnrolledAs: the browser signed in as another of the accounts here. Its login is kept there: that account is
// signed in, what waited moves to it, and nothing failed.
void enrolled_as() {
    Server s;
    s.sessions[1].account = "v1";
    s.sessions[3] = {"f", "a2", false};
    s.hub->report_signed_in("v1", false);
    CHECK(s.hub->act(kOne, claim(1, "v1", 1)).empty() && s.started.size() == 1);
    s.hub->sign_in_enrolled_as("v1", "a1", "claude", 1);        // the provider's word is missing: no sign-in, and asked again
    CHECK(s.hub->signed_in().empty() && s.hub->sign_ins().flowOf("v1")->first == 2);
    CHECK(s.hub->act(kOne, claim(1, "v1", 2)).empty());
    s.probe["a1"] = true;
    s.hub->sign_in_enrolled_as("v1", "a1", "claude", 1);        // an ended flow's
    s.hub->sign_in_enrolled_as("v1", "g1", "claude", 2);        // another provider's account: that is no login of it
    CHECK(s.hub->signed_in().empty());
    CHECK(s.hub->act(kOne, claim(1, "v1", s.hub->sign_ins().flowOf("v1")->first)).empty());
    s.lines.clear();
    s.hub->sign_in_enrolled_as("v1", "a1", "claude", s.hub->sign_ins().flowOf("v1")->first);
    CHECK(s.hub->signed_in() == std::set<std::string>{"a1"} && s.signed_in == std::vector<std::string>{"a1"});
    CHECK(s.moved == std::vector<std::string>{"1>a1"} && s.sessions[3].account == "a2");
    for (const std::string& l : s.lines) CHECK(l.find("ended without a login") == std::string::npos);
    s.clean();
}

// A login finished after its flow had ended is there all the same: the account is signed in, and no offer is left.
void finished_late() {
    Server s;
    s.hub->report_signed_in("c1", false);
    CHECK(s.hub->act(kOne, act(PrivateActionKind::SignInClaim, 1)).empty());
    s.now += kSignInDeadlineMs;
    s.hub->tick();
    CHECK(s.hub->sign_ins().flowOf("c1")->first == 2);
    s.hub->sign_in_late("c1");
    CHECK(s.hub->signed_in().count("c1") == 1 && !s.hub->sign_ins().live("c1") && s.signed_in == std::vector<std::string>{"c1"});
}

// A provider this server has no program for is not signed in here: its login is asked for by a paste, where it has one.
void no_program() {
    Server s;
    SignInHub::Runner r;
    r.signs_in = [](const HubAccount& a) { return a.provider == "codex"; };
    s.hub->set_runner(std::move(r), "studio");
    s.hub->report_signed_in("a1", false);
    CHECK(!s.hub->sign_ins().live("a1") && s.hub->state_for(kOne).requests.size() == 1);
    s.hub->report_signed_in("c1", false);
    CHECK(s.hub->sign_ins().live("c1"));
}

}  // namespace

int main() {
    asks();
    vault();
    own_ask();
    sign_in();
    window_goes();
    claims_checked();
    switches();
    pasted_code();
    device();
    enrolled();
    enrolled_as();
    finished_late();
    no_program();
    no_card_unasked();
    older_windows();
    late();
    retired();
    codec();
    if (failures != 0) std::fprintf(stderr, "signin_hub_test: %d checks failed\n", failures);
    return failures == 0 ? 0 : 1;
}
