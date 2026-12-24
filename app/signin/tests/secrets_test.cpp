// The secret desk and the window's prompt (secrets.h): each request answered once, a value that arrives never dropped,
// and none ever said. v1.0.80's tests/server/secrets_test.cpp, the groups that need no hub.
//
//   secrets_test [group]

#include "leak_scan.h"
#include "secrets.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace {

using namespace nexus;
namespace signin = nexus::app::signin;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

// The fake values: made up here, long enough that no other text holds them by chance.
const std::string kValue = "fakeQm8vTrXw" + std::string(64, 'z');
const std::string kOther = "fakePw3kGdHb" + std::string(64, 'y');
const char* const kToken = "oauth-token";

bool holds(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

// Whether `text` gives either fake value away: the value, a run of 8 of its bytes, its hex or base64, or its length
// beside an account's name (leak_scan.h).
bool leaks(const std::string& text) {
    static const std::vector<test::LeakScan> scans{test::LeakScan(kValue, "a1"), test::LeakScan(kValue, "a2"),
                                                   test::LeakScan(kOther, "a1"), test::LeakScan(kOther, "a2")};
    return std::any_of(scans.begin(), scans.end(), [&](const test::LeakScan& s) { return s.in(text); });
}

signin::SecretAsker asker(signin::SessionId session, std::uint64_t ask) {
    return signin::SecretAsker{session, ask, session == 0 ? std::string() : std::string("f")};
}

// The account's file, in memory.
struct Keeper : signin::SecretKeeper {
    std::map<std::string, std::string> files;
    std::map<std::string, std::string> vaultFiles;
    bool vaultEnabled = true;
    bool vaultFail = false;
    std::size_t writes = 0;
    bool fail = false;
    bool unconfirmed = false;
    signin::Kept keep(const std::string& account, const std::string& what, const signin::SecretValue& value,
                    std::string* why) override {
        if (fail) {
            *why = "the disk is full";
            return signin::Kept::Failed;
        }
        files[account + "/" + what] = value.bytes();
        ++writes;
        if (unconfirmed) {
            *why = "the directory's sync failed";
            return signin::Kept::Unconfirmed;
        }
        return signin::Kept::Durable;
    }
    bool supportsVault() const override { return vaultEnabled; }
    signin::Kept keepVault(const std::string& ai, const std::string& account, const std::string& name,
                         const signin::SecretValue& value, std::string* why) override {
        if (vaultFail) {
            if (why) *why = "vault store refused";
            return signin::Kept::Failed;
        }
        vaultFiles[ai + "/" + account + "/" + name] = value.bytes();
        return signin::Kept::Durable;
    }
};
void desk() {
    signin::SecretDesk d;
    Keeper k;
    signin::SecretEffects e = d.ask(1, asker(1, 1), "a1", kToken, "why", true, 1000);
    CHECK(e.changed && e.replies.empty() && d.open().size() == 1 && d.isOpen(1));
    CHECK(e.notes.size() == 1 && e.notes[0].what == "asked" && e.log.size() == 1 && e.log[0].event == "asked");
    CHECK(d.deadline() == 1000 + signin::kSecretDeadlineMs);
    // One open per account: a second ask for a1 is refused at once, busy.
    e = d.ask(2, asker(1, 2), "a1", kToken, "", true, 1001);
    CHECK(!e.changed && e.replies.size() == 1 && !e.replies[0].stored && e.replies[0].reason == signin::reason::kBusy);
    CHECK(d.stateOf(2) == signin::SecretState::Refused && d.open().size() == 1);
    // No window that can take it: no-client, at once.
    e = d.ask(3, asker(0, 0), "a2", kToken, "", false, 1002);
    CHECK(e.replies.size() == 1 && e.replies[0].reason == signin::reason::kNoClient && !d.isOpen(3));
    // The first answer is kept, and the asker hears stored, nothing more.
    e = d.answer(1, signin::SecretValue(kValue), k, 1000);
    CHECK(e.replies.size() == 1 && e.replies[0].stored && e.replies[0].reason.empty());
    CHECK(e.replies.size() == 1 && e.replies[0].asker == asker(1, 1) && e.replies[0].id == 1);
    CHECK(k.files["a1/oauth-token"] == kValue && d.stateOf(1) == signin::SecretState::Stored && e.changed);
    // A second answer, or a cancel, for it: late, nothing written, nobody answered again.
    e = d.answer(1, signin::SecretValue(kOther), k, 1000);
    CHECK(e.replies.empty() && k.writes == 1 && e.log.size() == 1 && e.log[0].event == "late" && !e.changed);
    e = d.cancel(1);
    CHECK(e.replies.empty() && e.log.size() == 1 && e.log[0].event == "late");
    // Escape: cancelled.
    d.ask(4, asker(1, 3), "a1", kToken, "", true, 2000);
    e = d.cancel(4);
    CHECK(e.replies.size() == 1 && e.replies[0].reason == signin::reason::kCancelled && e.changed);
    // The file could not be written: never refused. The value is held, the asker not answered yet, the dialogs closed,
    // and the keeper's reason in the log alone.
    d.ask(5, asker(1, 4), "a1", kToken, "", true, 3000);
    k.fail = true;
    e = d.answer(5, signin::SecretValue(kValue), k, 3000);
    CHECK(e.replies.empty() && e.changed && !d.isOpen(5) && d.stateOf(5) == signin::SecretState::Holding);
    CHECK(e.log.size() == 1 && e.log[0].event == "holding" && holds(e.log[0].detail, "the disk is full"));
    CHECK(e.notes.size() == 1 && e.notes[0].what == "holding" && holds(e.notes[0].text, "nothing needs pasting again"));
    CHECK(d.holding().size() == 1 && d.busy("a1") && d.waiting(1) && d.retryAt() == 3000 + signin::kSecretRetryFirstMs);
    // Held: a new ask for a1 is busy, and a second answer for 5 (another window's) is late.
    e = d.ask(51, asker(0, 0), "a1", kToken, "", true, 3001);
    CHECK(e.replies.size() == 1 && e.replies[0].reason == signin::reason::kBusy);
    e = d.answer(5, signin::SecretValue(kOther), k, 3001);
    CHECK(e.log.size() == 1 && e.log[0].event == "late" && k.files.count("a1/oauth-token") == 1 &&
          k.files["a1/oauth-token"] == kValue);
    // Not before its time; at its time, still failing: held again, twice as far off.
    e = d.retry(3999, k);
    CHECK(e.log.empty() && d.stateOf(5) == signin::SecretState::Holding);
    e = d.retry(4000, k);
    CHECK(e.replies.empty() && e.notes.empty() && e.log.size() == 1 && e.log[0].event == "holding");
    CHECK(d.retryAt() == 4000 + 2 * signin::kSecretRetryFirstMs);
    // The backoff stops growing at a minute.
    std::uint64_t at = 4000;
    for (int i = 0; i < 12; ++i) {
        at = *d.retryAt();
        d.retry(at, k);
    }
    CHECK(*d.retryAt() - at == signin::kSecretRetryMaxMs);
    // The disk fixed: the next retry writes it, the asker hears "stored", and the desk holds the value no longer.
    k.fail = false;
    e = d.retry(*d.retryAt(), k);
    CHECK(e.replies.size() == 1 && e.replies[0].stored && e.replies[0].id == 5 && e.replies[0].reason.empty());
    CHECK(e.stored.size() == 1 && e.stored[0].id == 5 && d.stateOf(5) == signin::SecretState::Stored);
    CHECK(d.holding().empty() && !d.retryAt() && !d.busy("a1") && k.files["a1/oauth-token"] == kValue);
    // In its file, its durability unconfirmed: held as well, and "stored" only once a write is durable.
    d.ask(50, asker(1, 40), "a1", kToken, "", true, 5000);
    k.unconfirmed = true;
    e = d.answer(50, signin::SecretValue(kOther), k, 5000);
    CHECK(e.replies.empty() && d.stateOf(50) == signin::SecretState::Holding && k.files["a1/oauth-token"] == kOther);
    CHECK(e.log.size() == 1 && e.log[0].event == "holding" && holds(e.log[0].detail, "the directory's sync failed"));
    k.unconfirmed = false;
    e = d.retry(5000 + signin::kSecretRetryFirstMs, k);
    CHECK(e.replies.size() == 1 && e.replies[0].stored && d.stateOf(50) == signin::SecretState::Stored);
    // Not the shape of a token: refused malformed at once, the request ended, nothing written; the person is told.
    for (const char* bad : {"two words", "two\nlines", "tab\there", "caf\xc3\xa9"}) {
        d.ask(52, asker(1, 42), "a2", kToken, "", true, 5100);
        e = d.answer(52, signin::SecretValue(bad), k, 5100);
        CHECK(e.replies.size() == 1 && !e.replies[0].stored && e.replies[0].reason == signin::reason::kMalformed);
        CHECK(e.replies[0].account == "a2" && e.replies[0].what == kToken && k.files.count("a2/oauth-token") == 0);
        CHECK(e.log.size() == 1 && e.log[0].event == "malformed" && !holds(e.log[0].line(), bad));
        CHECK(e.notes.size() == 1 && holds(e.notes[0].text, "not one token") && !d.isOpen(52));
    }
    CHECK(signin::secretShape(kToken, signin::SecretValue(kValue)).empty());
    CHECK(!signin::secretShape(kToken, signin::SecretValue("")).empty());
    CHECK(!signin::secretShape(kToken, signin::SecretValue(std::string(signin::kSecretValueBytes + 1, 'x'))).empty());
    CHECK(signin::secretShape(kToken, signin::SecretValue(std::string(signin::kSecretValueBytes, 'x'))).empty());
    // Refused before any request: busy, id 0, the reason in its lines, nothing opened.
    e = d.refuseAtOnce(asker(1, 41), "a1", kToken, "one of its asks is open already");
    CHECK(e.replies.size() == 1 && e.replies[0].id == 0 && !e.replies[0].stored &&
          e.replies[0].reason == signin::reason::kBusy && e.replies[0].asker == asker(1, 41) && !e.changed);
    CHECK(e.notes.size() == 1 && holds(e.notes[0].text, "not asked for: one of its asks is open already"));
    CHECK(e.log.size() == 1 && holds(e.log[0].line(), "busy: not asked: session 1"));
    // The deadline: not a millisecond before it, then timeout; the other request stays open.
    d.ask(6, asker(1, 5), "a9", kToken, "", true, 4000);
    d.ask(7, asker(0, 0), "a2", kToken, "", true, 4001);
    CHECK(d.deadline() == 4000 + signin::kSecretDeadlineMs);
    e = d.expire(4000 + signin::kSecretDeadlineMs - 1);
    CHECK(e.replies.empty() && d.isOpen(6));
    e = d.expire(4000 + signin::kSecretDeadlineMs);
    CHECK(e.replies.size() == 1 && e.replies[0].id == 6 && e.replies[0].reason == signin::reason::kTimeout);
    CHECK(d.isOpen(7) && d.deadline() == 4001 + signin::kSecretDeadlineMs);
    // An answer that crossed the deadline, for the newest request of its account: still stored, its asker (told
    // "timeout" already) not answered again, its session told.
    CHECK(d.stateOf(6) == signin::SecretState::Expired);
    e = d.answer(6, signin::SecretValue(kValue), k, 4000 + signin::kSecretDeadlineMs + 5);
    CHECK(e.replies.empty() && d.stateOf(6) == signin::SecretState::Stored && k.files["a9/oauth-token"] == kValue);
    CHECK(e.notes.size() == 1 && holds(e.notes[0].text, "stored after all") && e.stored.size() == 1);
    // Once a newer request for its account has been open, an expired one's answer is late.
    d.ask(8, asker(1, 6), "a9", kToken, "", true, 5000);
    d.expire(5000 + signin::kSecretDeadlineMs);
    d.ask(9, asker(1, 7), "a9", kToken, "", true, 5001 + signin::kSecretDeadlineMs);
    d.cancel(9);
    e = d.answer(8, signin::SecretValue(kOther), k, 5002 + signin::kSecretDeadlineMs);
    CHECK(e.log.size() == 1 && e.log[0].event == "stored" && k.files["a9/oauth-token"] == kOther);
    d.ask(10, asker(1, 8), "a9", kToken, "", true, 6000);
    d.expire(6000 + signin::kSecretDeadlineMs);
    d.ask(11, asker(1, 9), "a9", kToken, "", true, 6001 + signin::kSecretDeadlineMs);
    e = d.answer(10, signin::SecretValue(kValue), k, 6002 + signin::kSecretDeadlineMs);
    CHECK(e.log.size() == 1 && e.log[0].event == "late" && k.files["a9/oauth-token"] == kOther);
    d.cancel(11);
    // A value held when the server ends is lost, and said so; every open request is dropped, its asker not answered
    // (it ends with the server); an expired request is forgotten.
    d.ask(12, asker(1, 10), "a1", kToken, "", true, 7000);
    k.fail = true;
    d.answer(12, signin::SecretValue(kValue), k, 7000);
    k.fail = false;
    d.ask(13, asker(1, 11), "a2", kToken, "", true, 7000);
    d.expire(7000 + signin::kSecretDeadlineMs);
    d.ask(14, asker(0, 0), "a3", kToken, "", true, 8000 + signin::kSecretDeadlineMs);
    e = d.drop();
    CHECK(e.replies.empty() && e.log.size() == 2 && e.log[0].event == "dropped" && e.log[0].id == 14);
    CHECK(e.log[1].event == "lost" && e.log[1].id == 12 && holds(e.log[1].detail, "must be pasted again"));
    CHECK(d.stateOf(14) == signin::SecretState::Dropped && d.open().empty() && !d.deadline());
    CHECK(d.stateOf(12) == signin::SecretState::Dropped && d.holding().empty() && !d.retryAt());
    CHECK(d.stateOf(13) == signin::SecretState::Refused);
    CHECK(!d.stateOf(99));
    // A login retired (the account now requires verified sign-in): an open request is refused, cancelled; a held value
    // is discarded, not written; each is said in its session and the log, its asker answered unless told "timeout"
    // already, and no value is in any of it.
    {
        signin::SecretDesk r;
        Keeper kr;
        const std::uint64_t t = 100 + signin::kSecretDeadlineMs;
        r.ask(3, asker(2, 3), "a3", kToken, "", true, 100);
        r.expire(t);
        CHECK(r.stateOf(3) == signin::SecretState::Expired);
        r.ask(1, asker(1, 1), "a1", kToken, "", true, t);
        r.ask(2, asker(1, 2), "a2", kToken, "", true, t);
        r.ask(4, asker(2, 4), "a4", kToken, "", true, t);
        kr.fail = true;
        r.answer(2, signin::SecretValue(kValue), kr, t);
        r.answer(3, signin::SecretValue(kOther), kr, t + 1);
        kr.fail = false;
        CHECK(r.stateOf(2) == signin::SecretState::Holding && r.stateOf(3) == signin::SecretState::Holding);
        auto said = [&](const signin::SecretEffects& x, std::uint64_t id, const char* event) {
            bool clean = true;
            for (const auto& n : x.notes) clean = clean && !leaks(n.text);
            for (const auto& l : x.log) clean = clean && !leaks(l.line());
            return clean && x.notes.size() == 1 && x.notes[0].id == id && x.notes[0].what == "refused" &&
                holds(x.notes[0].text, "requires verified sign-in") && x.log.size() == 1 && x.log[0].id == id &&
                x.log[0].event == event && holds(x.log[0].detail, "requires verified sign-in");
        };
        e = r.retireLogin("a1", kToken);
        CHECK(said(e, 1, "cancelled") && e.replies.size() == 1 && e.replies[0].reason == signin::reason::kCancelled);
        CHECK(r.stateOf(1) == signin::SecretState::Refused && e.changed);
        e = r.retireLogin("a2", kToken);
        CHECK(said(e, 2, "discarded") && e.replies.size() == 1 && e.replies[0].id == 2 && !e.replies[0].stored);
        CHECK(!e.notes.empty() && holds(e.notes[0].text, "arrived was not stored"));
        CHECK(r.stateOf(2) == signin::SecretState::Refused && r.holding().size() == 1);
        e = r.retireLogin("a3", kToken);
        CHECK(said(e, 3, "discarded") && e.replies.empty());
        CHECK(r.stateOf(3) == signin::SecretState::Refused && r.holding().empty() && !r.retryAt());
        CHECK(kr.writes == 0 && kr.files.empty() && r.isOpen(4));
    }
    // It remembers the most recent ended requests only.
    for (std::uint64_t id = 100; id < 100 + signin::SecretDesk::kKeptEnded + 10; ++id) {
        d.ask(id, asker(0, 0), "a1", kToken, "", false, 5000);
    }
    CHECK(!d.stateOf(100) && d.stateOf(100 + signin::SecretDesk::kKeptEnded + 9) == signin::SecretState::Refused);
    // Past that many, an expired request that is still the newest of its account is remembered: a late answer for it
    // is stored, however many requests of other accounts ended since. One a later request of its account superseded
    // (stored) is forgotten first, so its late answer stays late and never overwrites the later value.
    {
        signin::SecretDesk m;
        Keeper km;
        const std::uint64_t t = 1000 + signin::kSecretDeadlineMs;
        m.ask(1, asker(1, 1), "a1", kToken, "", true, 1000);
        m.ask(2, asker(1, 2), "a2", kToken, "", true, 1000);
        m.expire(t);
        m.ask(3, asker(1, 3), "a2", kToken, "", true, t);
        m.answer(3, signin::SecretValue(kOther), km, t);
        CHECK(m.stateOf(1) == signin::SecretState::Expired && m.stateOf(3) == signin::SecretState::Stored);
        for (std::uint64_t id = 10; id < 10 + 2 * signin::SecretDesk::kKeptEnded; ++id) {
            m.ask(id, asker(0, 0), "a3", kToken, "", false, t);
        }
        CHECK(m.stateOf(1) == signin::SecretState::Expired && !m.stateOf(2) && !m.stateOf(3));
        e = m.answer(1, signin::SecretValue(kValue), km, t + 1);
        CHECK(e.log.size() == 1 && e.log[0].event == "stored" && km.files["a1/oauth-token"] == kValue);
        e = m.answer(2, signin::SecretValue(kValue), km, t + 1);
        CHECK(e.log.size() == 1 && e.log[0].event == "late" && km.files["a2/oauth-token"] == kOther);
    }
}

void prompt() {
    const signin::SecretRequest r1{1, "a1", kToken, 1, "f", "the login expired"};
    const signin::SecretRequest r2{2, "a2", kToken, 0, "", ""};
    signin::SecretPrompt p;
    std::uint64_t id = 0;
    signin::SecretValue v;
    CHECK(p.showing() == nullptr && !p.submit(&id, &v) && !p.cancel(&id));
    p.type("nothing shows");
    CHECK(p.typed().empty());
    // The oldest shows, whatever the order received.
    CHECK(p.received({r2, r1}) && p.showing() != nullptr && p.showing()->id == 1);
    CHECK(!p.received({r1, r2}) && p.showing()->id == 1);
    // Nothing but blanks: Enter sends nothing.
    p.type("  \r\n");
    CHECK(!p.submit(&id, &v) && p.showing() != nullptr);
    // A paste with a line break and spaces at its ends: the value goes without them, once, and the field is wiped.
    p.type(" " + kValue + "\r\n");
    CHECK(p.typed().bytes() == " " + kValue + "\r\n");
    CHECK(p.submit(&id, &v) && id == 1 && v.bytes() == kValue && p.typed().empty() && p.showing() == nullptr);
    CHECK(p.answered().count(1) == 1);
    // The next state: r1, answered here, never shows again; r2 does.
    CHECK(p.received({r1, r2}) && p.showing() != nullptr && p.showing()->id == 2);
    // r2 leaves the state (answered in another window): the dialog closes, wiping what was typed.
    p.type("x");
    CHECK(p.received({r1}) && p.showing() == nullptr && p.typed().empty());
    // Escape.
    const signin::SecretRequest r3{3, "a2", kToken, 0, "", ""};
    CHECK(p.received({r1, r3}) && p.cancel(&id) && id == 3 && p.showing() == nullptr);
    // The link lost: the dialog, the field and the answers are gone; the server's next state decides again.
    p.lost();
    CHECK(p.view().empty() && p.answered().empty() && p.showing() == nullptr);
    CHECK(p.received({r1}) && p.showing() != nullptr && p.showing()->id == 1);
}

// The search itself (tests/leak_scan.h): each way a value can be given away is found, inside other text, and text that
// holds none of them is clean.
void leak_scan() {
    const std::string v = kValue;
    const test::LeakScan scan(v, "a1");
    CHECK(scan.in("before " + v + " after"));
    CHECK(scan.in("x" + v.substr(13, 8) + "x"));                                    // a run of 8 of its bytes
    CHECK(!scan.in("x" + v.substr(13, 7) + "x"));                                   // 7 is not a run
    for (const bool upper : {false, true}) {
        CHECK(scan.in("hex: " + test::LeakScan::hex(v.substr(3, 9), upper) + "."));   // its hex, from any byte
    }
    for (std::size_t shift = 0; shift < 4; ++shift) {
        for (const bool url : {false, true}) {
            CHECK(scan.in("b64=" + test::LeakScan::base64(v.substr(shift), url)));  // its base64, at any alignment
            CHECK(scan.in("b64=" + test::LeakScan::base64(v.substr(shift, 30), url)));
        }
    }
    const std::string length = std::to_string(v.size());
    CHECK(scan.in("the account a1 was given a value of " + length + " bytes"));
    CHECK(scan.in(length + " bytes went to a1"));
    CHECK(!scan.in("the account a1 was given a value of 1" + length + " bytes"));   // another number
    CHECK(!scan.in("a value of " + length + " bytes, and " + std::string(80, '.') + " a1"));    // too far away
    CHECK(!test::LeakScan(v).in("a1 " + length));                                  // no account: no length check
    CHECK(!scan.in("secret request 1: a1's oauth-token was stored"));
    CHECK(!scan.in(test::LeakScan::hex(kOther, false) + test::LeakScan::base64(kOther, false)));
}

} // namespace

int main(int argc, char** argv) {
    const struct { const char* name; void (*run)(); } groups[] = {
        {"desk", desk}, {"prompt", prompt}, {"leak_scan", leak_scan}};
    bool ran = false;
    for (const auto& g : groups) {
        if (argc > 1 && std::string(argv[1]) != g.name) continue;
        g.run();
        ran = true;
    }
    if (!ran) {
        std::fprintf(stderr, "secrets_test: no group %s\n", argc > 1 ? argv[1] : "");
        return 2;
    }
    if (failures != 0) std::fprintf(stderr, "secrets_test: %d checks failed\n", failures);
    return failures == 0 ? 0 : 1;
}
