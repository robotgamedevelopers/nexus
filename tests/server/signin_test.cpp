// Tests of in-app sign-in (docs/secrets.md "Sign-in", src/sync/signin.h): the URL and callback parsing, the server's
// desk, the window's opener, the one-shot gate, the token scanner, the codecs (the three actions up, the offers down
// and their absence for older peers), the hub over the server's store with the runner's hooks recorded, and the leak
// test: a made-up URL, callback and token through a whole sign-in, then every output searched for their bytes.
//
// Every group is a unit group: logic only, no time (the clock is an argument), no sockets, no processes, no files (the
// store is a MemFs, the account's file a map). Every URL, code, state and token is made up here: never a real one, and
// no real sign-in page is ever loaded.
//
//   signin_test            runs every group
//   signin_test <group>    runs one

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "accounts/registry.h"
#include "leak_scan.h"
#include "server/durable.h"
#include "server/signin_wait.h"
#include "server/secret_lines.h"
#include "store/fs.h"
#include "sync/actions.h"
#include "sync/codec.h"
#include "sync/formats.h"
#include "sync/hub.h"
#include "sync/secrets.h"
#include "sync/sessions.h"
#include "sync/signin.h"
#include "sync/wire.h"

namespace {

using namespace nexus;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

// The made-up values. The state and the code are long and odd enough that no other text holds them by chance; the
// URL's own words (its host, its path) are not secret, so the scans look for its state, and the code, and the token.
const std::string kState = "fakeStQm8vTrXw4kGdHbN2pL7cJ9sZ1aE6";
const std::string kCode = "fakeCoPw3kGdHbX5rT8yU2iO4mN7qW1eR9";
const std::string kOtherState = "fakeStOtherZ3xY6vB8nM1lK4jH7gF2dS";
const std::string kUrl = "https://claude.com/cai/oauth/authorize?code=true&client_id=fake-client&response_type=code"
                         "&redirect_uri=http%3A%2F%2Flocalhost%3A54545%2Fcallback&scope=user%3Ainference&state=" + kState;
const std::string kToken = "sk-ant-oat01-fakeTkZq8wX3cV6bN9mA2sD5fG7hJ1kL4pO0iU" + std::string(55, 'q') + "AA";
const std::string kApiKey = "sk-ant-api03-fakeKyZq8wX3cV6bN9mA2sD5fG7hJ1kL4pO0iU" + std::string(55, 'k') + "AA";
const std::string kCallback = "code=" + kCode + "&state=" + kState;

bool holds(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

bool leaks(const std::string& text) {
    static const std::vector<test::LeakScan> scans{
        test::LeakScan(kState), test::LeakScan(kCode), test::LeakScan(kToken, "a1"), test::LeakScan(kApiKey, "a1"),
        test::LeakScan(kToken, "a2"), test::LeakScan(kOtherState)};
    return std::any_of(scans.begin(), scans.end(), [&](const test::LeakScan& s) { return s.in(text); });
}

sync::SecretValue secret(const std::string& s) {
    return sync::SecretValue(s);
}

// ---------------------------------------------------------------------------------------------------------------------

void urls() {
    sync::SignInTarget t;
    // The choose-the-account form of Claude's sign-in (Glenn, 2026-12-01, of the authorize page taking the browser's
    // own Claude session without a word: "it's a footgun"): Claude's login page with the email filled in, returning to
    // the authorize page with the same query less the hint. The address claude.ai itself sends a browser with no
    // session to has this shape.
    const std::string authorize = "code=true&client_id=c1&response_type=code&redirect_uri=http%3A%2F%2Flocalhost%3A"
                                  "49862%2Fcallback&scope=user%3Aprofile+user%3Ainference&state=S1";
    const std::string chosen = "https://claude.ai/login?email=glenn.fiedler%40gmail.com&selectAccount=true&returnTo="
        "%2Foauth%2Fauthorize%3Fcode%3Dtrue%26client_id%3Dc1%26response_type%3Dcode%26redirect_uri%3Dhttp%253A%252F"
        "%252Flocalhost%253A49862%252Fcallback%26scope%3Duser%253Aprofile%2Buser%253Ainference%26state%3DS1";
    for (const std::string page : {"https://claude.com/cai/oauth/authorize?", "https://claude.ai/oauth/authorize?"}) {
        CHECK(sync::claudeChooseAccountUrl(page + authorize + "&login_hint=other%40example.test",
                                           "glenn.fiedler@gmail.com") == chosen);
        CHECK(sync::claudeChooseAccountUrl(page + "login_hint=x%40y&" + authorize, "glenn.fiedler@gmail.com") == chosen);
        CHECK(sync::claudeChooseAccountUrl(page + authorize, "glenn.fiedler@gmail.com") == chosen);
    }
    // Its host is one a Claude sign-in may open, and what comes back from it is the authorize page as it was.
    CHECK(sync::urlHost(chosen) == "claude.ai");
    CHECK(sync::queryValue(chosen.substr(chosen.find('?') + 1), "returnTo") == "/oauth/authorize?" + authorize);
    CHECK(sync::queryValue(chosen.substr(chosen.find('?') + 1), "email") == "glenn.fiedler@gmail.com");
    // Left as it is: no email, another page or host, a fragment, an empty query.
    for (const std::string& same : {std::string("https://claude.com/cai/oauth/authorize?") + authorize,
                                    std::string("https://platform.claude.com/oauth/authorize?") + authorize,
                                    std::string("https://claude.com/other?") + authorize,
                                    std::string("https://claude.ai.example.test/oauth/authorize?") + authorize,
                                    std::string("https://claude.ai/oauth/authorize?") + authorize + "#frag",
                                    std::string("https://claude.ai/oauth/authorize?")}) {
        const bool first = same == std::string("https://claude.com/cai/oauth/authorize?") + authorize;
        CHECK(sync::claudeChooseAccountUrl(same, first ? "" : "glenn.fiedler@gmail.com") == same);
    }
    CHECK(sync::parseSignInUrl("claude", kUrl, &t));
    CHECK(t.port == 54545 && t.path == "/callback" && t.state == kState);
    CHECK(sync::parseSignInUrl("claude", "https://claude.ai/a?redirect_uri=http://127.0.0.1:9/cb/x&state=s", &t));
    CHECK(t.port == 9 && t.path == "/cb/x" && t.state == "s");
    CHECK(sync::parseSignInUrl("claude", "https://platform.claude.com/a?redirect_uri=http%3A%2F%2Flocalhost%3A80&state=s",
                               &t) && t.path == "/");
    // Refused: not https, no state, a redirect elsewhere or with no port, port 0 or past 65535, a space, a redirect
    // that carries its own query.
    for (const std::string& bad : {
             std::string("http://claude.com/a?redirect_uri=http://localhost:9/cb&state=s"),
             std::string("https://claude.com/a?redirect_uri=http://localhost:9/cb"),
             std::string("https://claude.com/a?redirect_uri=http://evil.example:9/cb&state=s"),
             std::string("https://claude.com/a?redirect_uri=https://localhost:9/cb&state=s"),
             std::string("https://claude.com/a?redirect_uri=http://localhost/cb&state=s"),
             std::string("https://claude.com/a?redirect_uri=http://localhost:0/cb&state=s"),
             std::string("https://claude.com/a?redirect_uri=http://localhost:65536/cb&state=s"),
             std::string("https://claude.com/a b?redirect_uri=http://localhost:9/cb&state=s"),
             std::string("https://claude.com/a?redirect_uri=http%3A%2F%2Flocalhost%3A9%2Fcb%3Fx%3D1&state=s"),
             std::string("https://claude.com/a?redirect_uri=http://localhost.evil.example:9/cb&state=s"),
             std::string("https://claude.com/a?redirect_uri=http://localhost:9/cb&state=s\r\nX: y"),
             std::string("https://claude.com/a?redirect_uri=http://localhost:9/cb&state=s\x01"),
             std::string("https://claude.com/a?redirect_uri=http%3A%2F%2Flocalhost%3A9%2Fcb%20x&state=s"),
             std::string("https://claude.com/a?redirect_uri=http%3A%2F%2Flocalhost%3A9%2Fcb%0d%0aX%3Ay&state=s"),
             std::string("https://claude.com/a?redirect_uri=http%3A%2F%2Flocalhost%3A9%2Fcb%00x&state=s"),
             std::string("https://claude.com/a?redirect_uri=http%3A%2F%2Flocalhost%3A9%2Fcb%7fx&state=s"),
             std::string("https://claude.com/a"), std::string()}) {
        CHECK(!sync::parseSignInUrl("claude", bad, &t));
    }
    // The hosts: the one list per harness, compared byte for byte, at the server and in the window alike. Refused: a
    // look-alike in each form (userinfo before the host, a trailing dot, upper case, punycode, a host that only starts
    // or ends with the right name, a port), another host, and every host for a provider with no sign-in.
    const std::string rest = "/cai/oauth/authorize?redirect_uri=http://localhost:9/cb&state=s";
    for (const std::string& host : {"claude.com", "platform.claude.com", "claude.ai"}) {
        CHECK(sync::signInHostAllowed("claude", host) && sync::parseSignInUrl("claude", "https://" + host + rest, &t));
        CHECK(!sync::signInHostAllowed("codex", host) && !sync::parseSignInUrl("codex", "https://" + host + rest, &t));
    }
    for (const std::string& host : {"claude.com@evil.example", "evil.example@claude.com", "user:pw@claude.com",
                                    "claude.com.", "CLAUDE.COM", "Claude.com", "xn--claude-9ta.com", "xn--clude-dva.com",
                                    "claude.com.evil.example", "claude.community", "evilclaude.com", "claude.com:443",
                                    "claude.com:8443", "claude.co", "anthropic.com", "", "claude.com\\@evil.example",
                                    "claude.com%2eevil.example"}) {
        CHECK(!sync::parseSignInUrl("claude", "https://" + host + rest, &t));
    }
    CHECK(sync::urlHost("https://a.example:1/x?y") == "a.example:1" && sync::urlHost("https://u@h?q") == "u@h" &&
          sync::urlHost("https://h#f") == "h" && sync::urlHost("http://h/").empty());
    // The compare: equal bytes only, lengths aside.
    CHECK(sync::sameBytes(kState, kState) && !sync::sameBytes(kState, kOtherState) &&
          !sync::sameBytes(kState, kState + "x") && !sync::sameBytes("", "a") && sync::sameBytes("", ""));
    CHECK(sync::isQueryBytes(kCallback) && !sync::isQueryBytes(kCallback + "\r\nX: y") &&
          !sync::isQueryBytes("code=a b") && !sync::isQueryBytes("code=a\tb") && !sync::isQueryBytes("code=\x7f"));
    CHECK(sync::queryValue("a=1&b=x%20y+z&c", "b") == "x y z");
    CHECK(sync::queryValue("a=1&b=2", "c").empty() && sync::queryValue("ab=1&b=2", "b") == "2");
    CHECK(sync::queryValue("a=%zz%4", "a") == "%zz%4");

    CHECK(sync::isClaimToken("abc123") && !sync::isClaimToken("") && !sync::isClaimToken("a-b") &&
          !sync::isClaimToken(std::string(sync::kSignInTokenBytes + 1, 'a')));
    CHECK(kToken.size() == sync::kSubscriptionTokenBytes && kApiKey.size() == sync::kSubscriptionTokenBytes);
    CHECK(sync::isSubscriptionToken(secret(kToken)) && !sync::isSubscriptionToken(secret(kApiKey)));
    CHECK(!sync::isSubscriptionToken(secret("sk-ant-oat01-short")) &&
          !sync::isSubscriptionToken(secret(kToken + " trailing")));
    // Its exact shape: "sk-ant-oat01-" and token bytes, kSubscriptionTokenBytes (108) in all, not one more or fewer.
    CHECK(!sync::isSubscriptionToken(secret("sk-ant-oat02-" + kToken.substr(13))) &&
          !sync::isSubscriptionToken(secret("sk-ant-oatx1-" + kToken.substr(13))) &&
          !sync::isSubscriptionToken(secret(kToken + std::string(256, 'q'))) &&
          sync::isSubscriptionToken(secret("sk-ant-oat01-" + std::string(95, 'q'))) &&
          !sync::isSubscriptionToken(secret("sk-ant-oat01-" + std::string(96, 'q'))) &&
          !sync::isSubscriptionToken(secret("sk-ant-oat01-" + std::string(94, 'q'))) &&
          !sync::isSubscriptionToken(secret("sk-ant-oat01-" + std::string(94, 'q') + " ")) &&
          !sync::isSubscriptionToken(secret(kToken.substr(0, 107) + "!")));

    // Same machine: a loopback server, or the server's host name the window's own (first label, case aside).
    CHECK(sync::sameMachine("localhost", "", "") && sync::sameMachine("me@127.0.0.1", "", ""));
    CHECK(sync::sameMachine("[::1]:22", "", "") && sync::sameMachine("localhost:2222", "", ""));
    CHECK(sync::sameMachine("studio", "Studio.local", "studio") && sync::sameMachine("x", "studio", "STUDIO.lan"));
    CHECK(!sync::sameMachine("studio", "studio.local", "laptop") && !sync::sameMachine("studio", "", ""));
}

// ---------------------------------------------------------------------------------------------------------------------

void desk() {
    sync::SignInDesk d;
    d.setHost("studio.local");
    // Needed: offered, no process yet; a second need for the account changes nothing.
    sync::SignInEffects e = d.need(1, "a1", "claude");
    CHECK(e.changed && e.start.empty() && d.live("a1") && d.stateOf(1) == sync::SignInState::Needed);
    CHECK(e.log.size() == 1 && holds(e.log[0], "sign-in 1: a1: needed") && e.notes.size() == 1);
    e = d.need(2, "a1", "claude");
    CHECK(!e.changed && e.log.empty() && !d.stateOf(2));
    std::vector<sync::SignInOffer> o = d.offers();
    CHECK(o.size() == 1 && o[0].id == 1 && o[0].account == "a1" && o[0].opener.empty() && o[0].host == "studio.local" &&
          o[0].url.empty());
    // A claim with a bad token is late; a claim of a needed flow starts its process, due in 10 minutes.
    e = d.claim(1, "a-b", 1000);
    CHECK(!e.changed && e.start.empty() && d.stateOf(1) == sync::SignInState::Needed);
    e = d.claim(1, "w1", 1000);
    CHECK(e.changed && e.start.size() == 1 && e.start[0].id == 1 && e.start[0].account == "a1");
    CHECK(d.stateOf(1) == sync::SignInState::Started && d.deadline() == 1000 + sync::kSignInDeadlineMs);
    // A second window's claim, and the same window's again, start nothing.
    e = d.claim(1, "w2", 1001);
    CHECK(e.start.empty() && !e.changed && d.offers()[0].opener == "w1");
    e = d.claim(1, "w1", 1001);
    CHECK(e.start.empty() && !e.changed);
    // Opened before its URL: late. A URL for another flow id: late.
    CHECK(d.opened(1, "w1").log.size() == 1 && d.stateOf(1) == sync::SignInState::Started);
    CHECK(!d.url("a1", 9, secret(kUrl)).changed && d.stateOf(1) == sync::SignInState::Started);
    // The URL: offered to its holder (offers() carries it; the hub strips it for every other link).
    e = d.url("a1", 1, secret(kUrl));
    CHECK(e.changed && d.stateOf(1) == sync::SignInState::UrlSent);
    o = d.offers();
    CHECK(o.size() == 1 && o[0].url.bytes() == kUrl && o[0].opener == "w1");
    // Opened by another window: late; by its holder: waiting.
    CHECK(!d.opened(1, "w2").changed && d.stateOf(1) == sync::SignInState::UrlSent);
    CHECK(d.opened(1, "w1").changed && d.stateOf(1) == sync::SignInState::Waiting);
    // Callbacks: from another window, with another state, with neither code nor error: dropped, nothing replayed.
    CHECK(d.callback(1, "w2", secret(kCallback)).replays.empty());
    CHECK(d.callback(1, "w1", secret("code=" + kCode + "&state=" + kOtherState)).replays.empty());
    CHECK(d.callback(1, "w1", secret("state=" + kState)).replays.empty());
    CHECK(d.stateOf(1) == sync::SignInState::Waiting);
    // The matching one: replayed once, to the URL's own redirect.
    e = d.callback(1, "w1", secret(kCallback));
    CHECK(e.replays.size() == 1 && e.replays[0].query.bytes() == kCallback && e.replays[0].target.port == 54545 &&
          e.replays[0].target.path == "/callback" && d.stateOf(1) == sync::SignInState::CallbackForwarded);
    CHECK(d.callback(1, "w1", secret(kCallback)).replays.empty());
    // The token: captured, the flow ends, its process is ended, nothing is needed again.
    sync::SignInEffects p;
    CHECK(d.printed("a1", &p) == 1 && d.stateOf(1) == sync::SignInState::Captured && !d.live("a1"));
    CHECK(p.stop == std::vector<std::string>{"a1"} && p.needAgain.empty() && p.changed && d.offers().empty());
    CHECK(!d.deadline());
    // A login printed with no flow running is late: kept (the caller stores it), and a needed flow for the account,
    // made when the last ended, is dropped; nothing is needed again.
    sync::SignInEffects none;
    CHECK(d.printed("a1", &none) == 0 && none.log.size() == 1 && holds(none.log[0], "kept") && none.stop.empty());
    d.need(20, "a1", "claude");
    sync::SignInEffects late;
    CHECK(d.printed("a1", &late) == 0 && d.stateOf(20) == sync::SignInState::Dropped && !d.live("a1") &&
          late.needAgain.empty() && late.stop.empty() && late.changed);

    // Endings: a declined page (the replayed callback carried an error) is cancelled; any other exit failed; each
    // leaves the account needing a fresh flow.
    d.need(3, "a2", "claude");
    d.claim(3, "w1", 2000);
    d.url("a2", 3, secret(kUrl));
    d.opened(3, "w1");
    d.callback(3, "w1", secret("error=access_denied&state=" + kState));
    e = d.exited("a2", 3, "it exited 1");
    CHECK(d.stateOf(3) == sync::SignInState::Cancelled && e.needAgain == std::vector<std::string>{"a2"} &&
          e.stop.empty() && e.notes.size() == 1 && holds(e.notes[0].text, "declined"));
    d.need(4, "a2", "claude");
    d.claim(4, "w1", 2000);
    e = d.exited("a2", 4, "it exited 1");
    CHECK(d.stateOf(4) == sync::SignInState::Failed && e.needAgain == std::vector<std::string>{"a2"});
    // A URL that is not a sign-in URL with a local redirect fails the flow, its process ended.
    d.need(5, "a2", "claude");
    d.claim(5, "w1", 2000);
    e = d.url("a2", 5, secret("https://claude.com/?redirect_uri=http://evil.example:1/x&state=s"));
    CHECK(d.stateOf(5) == sync::SignInState::Failed && e.stop == std::vector<std::string>{"a2"});
    // A URL to a host not on the provider's list fails the flow the same way, with a plain line.
    d.need(10, "a2", "claude");
    d.claim(10, "w1", 2000);
    e = d.url("a2", 10, secret("https://claude.com.evil.example/oauth/authorize?redirect_uri=http://localhost:9/cb"
                               "&state=" + kState));
    CHECK(d.stateOf(10) == sync::SignInState::Failed && e.stop == std::vector<std::string>{"a2"} &&
          std::any_of(e.log.begin(), e.log.end(), [](const std::string& l) { return holds(l, "refused"); }));
    for (const std::string& l : e.log) {
        CHECK(!leaks(l) && !holds(l, "evil"));
    }
    // A callback with a control byte or a space in it is dropped: it is replayed as it came, in a request line.
    d.need(11, "a2", "claude");
    d.claim(11, "w1", 2000);
    d.url("a2", 11, secret(kUrl));
    d.opened(11, "w1");
    CHECK(d.callback(11, "w1", secret(kCallback + "\r\nX-Smuggled: 1")).replays.empty());
    CHECK(d.callback(11, "w1", secret(kCallback + "&x=a b")).replays.empty());
    CHECK(d.callback(11, "w1", secret(kCallback + "&x=\x01")).replays.empty());
    CHECK(d.stateOf(11) == sync::SignInState::Waiting && d.callback(11, "w1", secret(kCallback)).replays.size() == 1);
    d.signedIn("a2");
    // The deadline: past it the flow expires and its process is ended; not before.
    d.need(6, "a2", "claude");
    d.claim(6, "w1", 3000);
    CHECK(d.expire(3000 + sync::kSignInDeadlineMs - 1).log.empty() && d.stateOf(6) == sync::SignInState::Started);
    e = d.expire(3000 + sync::kSignInDeadlineMs);
    CHECK(d.stateOf(6) == sync::SignInState::Expired && e.stop == std::vector<std::string>{"a2"} &&
          e.needAgain == std::vector<std::string>{"a2"});
    // A window's link ends: its flows are let go of; another window takes it over, and nothing starts.
    d.need(7, "a2", "claude");
    d.claim(7, "w1", 4000);
    d.url("a2", 7, secret(kUrl));
    e = d.windowGone("w1");
    CHECK(e.changed && d.offers()[0].opener.empty() && d.offers()[0].url.empty() && e.stop.empty());
    e = d.claim(7, "w2", 4001);
    CHECK(e.start.empty() && e.changed && d.offers()[0].opener == "w2" && d.offers()[0].url.bytes() == kUrl);
    // Signed in otherwise: dropped, its process ended, nothing needed. The server ends: every flow dropped.
    e = d.signedIn("a2");
    CHECK(d.stateOf(7) == sync::SignInState::Dropped && e.stop == std::vector<std::string>{"a2"} && e.needAgain.empty());
    d.need(8, "a1", "claude");
    d.need(9, "a2", "claude");
    d.claim(9, "w1", 5000);
    e = d.drop();
    CHECK(d.offers().empty() && e.stop == std::vector<std::string>{"a2"} && e.needAgain.empty());
    CHECK(d.stateOf(8) == sync::SignInState::Dropped && d.stateOf(9) == sync::SignInState::Dropped);
    // No line of any of it carries the URL, the state, the code.
    for (const std::string& l : e.log) {
        CHECK(!leaks(l));
    }
}

// ---------------------------------------------------------------------------------------------------------------------

bool sameNever(const sync::SignInOffer&, const void*) {
    return false;
}

bool sameAlways(const sync::SignInOffer&, const void*) {
    return true;
}

void opener() {
    sync::SignInOpener w("w1");
    sync::SignInOffer a{1, "a1", "claude", "", "studio", {}, false};
    sync::SignInOffer b{2, "a2", "claude", "", "studio", {}, false};
    w.received({a, b});
    // Nothing until the person shows the overlay; then one claim, of the oldest offer, and the show is spent.
    CHECK(w.next(sameNever, nullptr).kind == sync::SignInOpener::Step::Kind::None);
    w.shown();
    sync::SignInOpener::Step s = w.next(sameNever, nullptr);
    CHECK(s.kind == sync::SignInOpener::Step::Kind::Claim && s.id == 1 && !w.armed());
    CHECK(w.next(sameNever, nullptr).kind == sync::SignInOpener::Step::Kind::None);
    // Shown again: the next offer not claimed before; never the same one twice.
    w.shown();
    s = w.next(sameNever, nullptr);
    CHECK(s.kind == sync::SignInOpener::Step::Kind::Claim && s.id == 2);
    w.shown();
    CHECK(w.next(sameNever, nullptr).kind == sync::SignInOpener::Step::Kind::None && w.armed());
    // Its URL arrives: opened once, with the gate first (another machine).
    a.opener = "w1";
    a.url = secret(kUrl);
    b.opener = "w9";
    w.received({a, b});
    s = w.next(sameNever, nullptr);
    CHECK(s.kind == sync::SignInOpener::Step::Kind::Open && s.id == 1 && s.url.bytes() == kUrl && s.gate &&
          s.target.port == 54545 && s.target.state == kState && w.gate() == 1);
    CHECK(w.next(sameNever, nullptr).kind == sync::SignInOpener::Step::Kind::None);
    // The flow leaves the state: the gate closes. Reconnected, nothing is claimed or opened twice.
    w.received({b});
    CHECK(w.gate() == 0);
    w.lost();
    CHECK(w.view().empty() && !w.armed() && w.claimed().size() == 2 && w.opened().size() == 1);
    w.received({a});
    w.shown();
    CHECK(w.next(sameNever, nullptr).kind == sync::SignInOpener::Step::Kind::None);
    // On the server's machine: opened with no gate.
    sync::SignInOpener local("w2");
    sync::SignInOffer c{3, "a1", "claude", "w2", "studio", secret(kUrl), false};
    local.received({c});
    s = local.next(sameAlways, nullptr);
    CHECK(s.kind == sync::SignInOpener::Step::Kind::Open && !s.gate && local.gate() == 0);
    // An offer whose URL another window holds, or a URL that does not parse, is never opened.
    sync::SignInOpener other("w3");
    other.received({c});
    CHECK(other.next(sameAlways, nullptr).kind == sync::SignInOpener::Step::Kind::None);
    // A URL that does not parse, or to a host not on the provider's list (the window's own check, as the server's):
    // refused, once, opened never, no gate; the window says so.
    sync::SignInOpener bad("w4");
    bad.received({sync::SignInOffer{4, "a1", "claude", "w4", "studio", secret("https://x.example/?state=s"), false},
                  sync::SignInOffer{5, "a2", "claude", "w4", "studio",
                                    secret("https://claude.com.evil.example/cai/oauth/authorize?redirect_uri="
                                           "http://localhost:9/cb&state=" + kState), false}});
    s = bad.next(sameNever, nullptr);
    CHECK(s.kind == sync::SignInOpener::Step::Kind::Refused && s.id == 4 && s.url.empty() && !s.gate &&
          bad.gate() == 0);
    s = bad.next(sameNever, nullptr);
    CHECK(s.kind == sync::SignInOpener::Step::Kind::Refused && s.id == 5 && s.url.empty() && bad.gate() == 0);
    CHECK(bad.next(sameNever, nullptr).kind == sync::SignInOpener::Step::Kind::None);
    // Two flows held by one window on another machine: the second page waits, unopened, while the first's gate waits
    // for its callback; it opens, with the gate, once that gate closes (models/SignIn.tla GateForEveryPage). A page
    // that needs no gate opens at once.
    sync::SignInOpener two("w5");
    const std::string url2 = "https://claude.com/cai/oauth/authorize?redirect_uri=http://localhost:54546/callback"
                             "&state=" + kOtherState;
    const sync::SignInOffer f1{6, "a1", "claude", "w5", "studio", secret(kUrl)};
    const sync::SignInOffer f2{7, "a2", "claude", "w5", "studio", secret(url2)};
    two.received({f1, f2});
    s = two.next(sameNever, nullptr);
    CHECK(s.kind == sync::SignInOpener::Step::Kind::Open && s.id == 6 && s.gate && two.gate() == 6);
    CHECK(two.next(sameNever, nullptr).kind == sync::SignInOpener::Step::Kind::None && two.opened().count(7) == 0);
    CHECK(two.next(sameAlways, nullptr).kind == sync::SignInOpener::Step::Kind::Open && two.gate() == 6);
    sync::SignInOpener queued("w5");
    queued.received({f1, f2});
    CHECK(queued.next(sameNever, nullptr).id == 6 && queued.next(sameNever, nullptr).kind ==
          sync::SignInOpener::Step::Kind::None);
    queued.gateClosed();
    s = queued.next(sameNever, nullptr);
    CHECK(s.kind == sync::SignInOpener::Step::Kind::Open && s.id == 7 && s.gate && s.target.port == 54546 &&
          s.target.state == kOtherState && queued.gate() == 7);
    // The first flow leaving the state closes its gate too, and the second opens.
    sync::SignInOpener left("w5");
    left.received({f1, f2});
    CHECK(left.next(sameNever, nullptr).id == 6);
    left.received({f2});
    s = left.next(sameNever, nullptr);
    CHECK(s.kind == sync::SignInOpener::Step::Kind::Open && s.id == 7 && left.gate() == 7);
    // A window with no claim token takes no part.
    sync::SignInOpener anonymous;
    anonymous.received({a});
    anonymous.shown();
    CHECK(anonymous.next(sameNever, nullptr).kind == sync::SignInOpener::Step::Kind::None);
}

// ---------------------------------------------------------------------------------------------------------------------

std::string get(const std::string& target) {
    return "GET " + target + " HTTP/1.1\r\nHost: localhost:54545\r\nAccept: */*\r\n\r\n";
}

void gate() {
    // The gate's connections: each has its time from its accept, whatever it sends (the time an argument here); one
    // past the cap is refused, and a slot freed is taken again.
    {
        sync::GateSlots slots;
        std::size_t slot = 99;
        for (std::size_t i = 0; i < sync::GateSlots::kConnections; ++i) {
            CHECK(slots.accept(1000 + i, &slot) && slot == i);
        }
        CHECK(!slots.accept(1100, &slot) && slots.used() == sync::GateSlots::kConnections);
        CHECK(slots.expire(1000 + sync::GateSlots::kConnectionMs - 1).empty());
        CHECK((slots.expire(1000 + sync::GateSlots::kConnectionMs) == std::vector<std::size_t>{0}));
        CHECK(slots.accept(20000, &slot) && slot == 0);
        slots.release(3);
        CHECK(slots.used() == sync::GateSlots::kConnections - 1 && slots.accept(20001, &slot) && slot == 3);
        // A slot trickling bytes is no different: its deadline is its accept's.
        CHECK(slots.expire(1001 + sync::GateSlots::kConnectionMs) == std::vector<std::size_t>{1});
        // At 30000: every slot but 3 (accepted at 20001) has run out.
        CHECK(slots.expire(30000).size() == sync::GateSlots::kConnections - 2 && slots.used() == 1);
        slots.release(99);
        CHECK(slots.used() == 1);
    }
    sync::SignInTarget t;
    CHECK(sync::parseSignInUrl("claude", kUrl, &t));
    // A callback whose query holds a space or a control byte is refused (it would be replayed as it came): a space
    // inside the request target, a tab, a DEL.
    {
        sync::CallbackGate c(t);
        sync::SecretValue q;
        std::string response;
        for (const std::string& smuggled : {"GET /callback?" + kCallback + "&x=a b HTTP/1.1\r\n\r\n",
                                            "GET /callback?" + kCallback + "&x=a\tb HTTP/1.1\r\n\r\n",
                                            "GET /callback?" + kCallback + "&x=\x7f HTTP/1.1\r\n\r\n"}) {
            CHECK(c.take(smuggled, &q, &response) == sync::CallbackGate::Verdict::Refuse && q.empty() && !c.taken());
        }
    }
    sync::CallbackGate g(t);
    sync::SecretValue q;
    std::string response;
    // Partial bytes: more.
    CHECK(g.take("GET /callback?code=", &q, &response) == sync::CallbackGate::Verdict::More && q.empty());
    // Anything not its callback is "not found" and changes nothing: another path, another state, no code or error, a
    // POST, a favicon, junk, a request past the cap with no end.
    for (const std::string& stray : {get("/favicon.ico"), get("/callback?code=" + kCode + "&state=" + kOtherState),
                                     get("/callback?state=" + kState), get("/callbackx?" + kCallback),
                                     get("/?" + kCallback), "POST /callback?" + kCallback + " HTTP/1.1\r\n\r\n",
                                     std::string("\r\n\r\n"), std::string("GET\r\n\r\n"),
                                     std::string(sync::CallbackGate::kRequestBytes + 10, 'x')}) {
        response.clear();
        CHECK(g.take(stray, &q, &response) == sync::CallbackGate::Verdict::Refuse && q.empty());
        CHECK(holds(response, "404 Not Found") && !g.taken());
    }
    // The one: taken, answered plainly, its query handed over.
    CHECK(g.take(get("/callback?" + kCallback), &q, &response) == sync::CallbackGate::Verdict::Take);
    CHECK(q.bytes() == kCallback && holds(response, "200 OK") && holds(response, "Sign-in response received. Return to nexus."));
    CHECK(!leaks(response) && g.taken());
    // After the one, every request is refused, the same one too.
    sync::SecretValue again;
    CHECK(g.take(get("/callback?" + kCallback), &again, &response) == sync::CallbackGate::Verdict::Refuse &&
          again.empty());
    // An error (the person declined) is taken too, and said so.
    sync::CallbackGate d(t);
    CHECK(d.take(get("/callback?error=access_denied&state=" + kState), &q, &response) ==
          sync::CallbackGate::Verdict::Take && holds(response, "not finished"));
}

// ---------------------------------------------------------------------------------------------------------------------

// What a token scanner fed `chunks` and then finished found: the login, or empty.
std::string scanToken(const std::vector<std::string>& chunks, sync::TokenScanner* keep = nullptr) {
    sync::TokenScanner own;
    sync::TokenScanner& s = keep != nullptr ? *keep : own;
    for (const std::string& c : chunks) {
        s.feed(c);
    }
    return s.finish() ? s.take().bytes() : std::string();
}

// What a URL scanner fed `chunks` found: the URL, or empty.
std::string scanUrl(const std::vector<std::string>& chunks) {
    sync::UrlScanner s("claude");
    for (const std::string& c : chunks) {
        if (s.feed(c)) {
            return s.take().bytes();
        }
    }
    return std::string();
}

// `text` cut in two at every byte, and fed a byte at a time: the token scanner finds `want` (empty: nothing) each way.
bool tokenEveryCut(std::string_view text, std::string_view want) {
    bool ok = true;
    for (std::size_t cut = 0; cut <= text.size(); ++cut) {
        sync::TokenScanner s;
        s.feed(text.substr(0, cut));
        s.feed(text.substr(cut));
        const std::string got = s.finish() ? s.take().bytes() : std::string();
        if (got != want) {
            std::fprintf(stderr, "  cut at %zu of %zu\n", cut, text.size());
            ok = false;
        }
    }
    sync::TokenScanner bytewise;
    for (std::size_t i = 0; i < text.size(); ++i) {
        bytewise.feed(text.substr(i, 1));
    }
    const std::string got = bytewise.finish() ? bytewise.take().bytes() : std::string();
    return ok && got == want;
}

bool urlEveryCut(std::string_view text, std::string_view want) {
    bool ok = true;
    for (std::size_t cut = 0; cut <= text.size(); ++cut) {
        sync::UrlScanner s("claude");
        std::string got;
        if (s.feed(text.substr(0, cut)) || s.feed(text.substr(cut))) {
            got = s.take().bytes();
        }
        if (got != want) {
            std::fprintf(stderr, "  cut at %zu of %zu\n", cut, text.size());
            ok = false;
        }
    }
    return ok;
}

void scanner() {
    const std::string E = "\x1b";
    // A second made-up login, of the same shape: an example line printed before the login, in the cases that need two.
    const std::string other = "sk-ant-oat01-fakeExQz7mV2cX9bN4lK8jH3gF6dS1aP5oI0uY" + std::string(55, 'x') + "AA";
    CHECK(other.size() == sync::kSubscriptionTokenBytes);

    // The token as `claude setup-token` prints it, among colours, cursor moves, a title and the words around it, cut
    // at every place and fed a byte at a time. Nothing is taken before the output ends (finish()).
    const std::string screen = E + "[2J" + E + "[HOpening browser...\r\n" + E + "]0;claude\x07" + E +
                               "[32m\xe2\x9c\x93 Long-lived token created" + E + "[0m\r\n\r\nYour OAuth token (valid for "
                               "1 year):\r\n\r\n" + E + "[1m" + kToken + E + "[22m\r\n\r\nStore this token securely.\r\n";
    CHECK(tokenEveryCut(screen, kToken));
    {
        sync::TokenScanner s;
        s.feed(screen);
        CHECK(!s.found() && s.candidates() == 1 && s.passedOver() == 0);
        CHECK(s.finish() && s.take().bytes() == kToken);
    }
    // The line under way when the output ends stands: nothing came after it.
    CHECK(scanToken({"token: " + kToken}) == kToken);
    // A line that names the prefix alone, and a run of token bytes longer than any login, are not a token.
    CHECK(scanToken({"tokens start with sk-ant- and go on\r\n" + std::string(9000, 'a') + "\n"}).empty());

    // The exact length: one byte fewer or more is no login, and its length (never its bytes) is what passedOver() says.
    for (const std::size_t n : {sync::kSubscriptionTokenBytes - 1, sync::kSubscriptionTokenBytes + 1}) {
        sync::TokenScanner s;
        const std::string run = "sk-ant-oat01-" + std::string(n - 13, 'q');
        CHECK(scanToken({"token:\r\n" + run + "\r\n"}, &s).empty() && s.passedOver() == n && s.candidates() == 0);
    }

    // A colour change (SGR) inside the token's bytes is hidden and the run goes on (a terminal's colour change mid-line);
    // around it, too.
    CHECK(tokenEveryCut(kToken.substr(0, 20) + E + "[0m" + kToken.substr(20) + "\n", kToken));
    CHECK(tokenEveryCut(E + "[1;33m" + kToken + E + "[0m\r\n", kToken));
    CHECK(tokenEveryCut(kToken.substr(0, 30) + E + "[38;5;12m" + kToken.substr(30) + "\n", kToken));

    // Every other escape form is a break between runs: around the token it leaves it whole; inside it, it cuts it in
    // two, and neither half is a login. A charset select (ESC, an intermediate byte, then its final byte), two-byte
    // escapes, CSIs that are not SGR (a cursor move, an erase, a private mode, an SGR-like final with an intermediate),
    // and the strings (OSC to BEL or ST, DCS, SOS, PM, APC to ST), whose bytes are never the terminal's text.
    const std::vector<std::string> breaks{
        E + "(B", E + ")0", E + "(0", E + "#8", E + "%G", E + " 7", E + "7", E + "8", E + "=", E + ">", E + "M", E + "c",
        E + "[?25l", E + "[2K", E + "[1A", E + "[G", E + "[1C", E + "[5;1H", E + "[1 m",
        E + "]0;title sk-ant-oat01-" + std::string(95, 'z') + "\x07", E + "]8;;https://x.example" + E + "\\",
        E + "Pq#0;2;0;0;0sk-ant-oat01-" + std::string(95, 'd') + E + "\\", E + "Xsos" + E + "\\", E + "^pm" + E + "\\",
        E + "_apc sk-ant-oat01-" + std::string(95, 'a') + E + "\\"};
    const std::vector<std::size_t> inside{3, 7, 13, 20, kToken.size() - 1};
    for (const std::string& esc : breaks) {
        bool around = tokenEveryCut("token:\r\n" + esc + kToken + "\r\n", kToken) &&
                      tokenEveryCut("token:\r\n" + kToken + esc + "\r\n", kToken) &&
                      tokenEveryCut("token:\r\n" + esc + kToken + esc + "\r\n", kToken);
        CHECK(around);
        for (const std::size_t at : inside) {
            const bool cut = tokenEveryCut("token:\r\n" + kToken.substr(0, at) + esc + kToken.substr(at) + "\r\n", "");
            CHECK(cut);
            if (!around || !cut) {
                std::fprintf(stderr, "  escape of %zu bytes at %zu\n", esc.size(), at);
            }
        }
    }

    // The second reader's inputs (made up, of our login's length).
    CHECK(tokenEveryCut("Your token:\r\n" + kToken + "\r\n", kToken));
    CHECK(tokenEveryCut(E + "]0;title\x07" + kToken + "\n", kToken));                           // OSC title, BEL
    CHECK(tokenEveryCut(E + "]8;;https://x" + E + "\\" + kToken + E + "]8;;" + E + "\\\n", kToken));   // OSC 8, ST
    CHECK(tokenEveryCut(E + "Pq#0" + E + "\\" + kToken + "\n", kToken));                        // DCS, ST
    CHECK(tokenEveryCut(E + "(B" + kToken + "\n", kToken));                                     // charset select
    CHECK(tokenEveryCut(E + "7" + kToken + E + "8\n", kToken));                                 // ESC 7, ESC 8
    CHECK(tokenEveryCut("\xe2\x9c\x93" + kToken + "\n", kToken));                               // a wide character
    CHECK(tokenEveryCut(kToken + "\xcc\x81\n", kToken));                                        // a combining one
    CHECK(tokenEveryCut(kToken + E + "[2K" + E + "[1A" + E + "[GStore it\n", kToken));          // erase, moves, text
    CHECK(tokenEveryCut(kToken + E + "[1CStore\n", kToken));                                    // a cursor forward
    CHECK(tokenEveryCut("Token" + E + "[5;1H" + kToken + "\n", kToken));                        // text, a move, token
    // The token directly followed by letters is one run longer than a login: two things joined, no login.
    {
        sync::TokenScanner s;
        CHECK(scanToken({kToken + "Store\n"}, &s).empty() && s.passedOver() == kToken.size() + 5);
    }
    // A placeholder overwritten by the token (a carriage return starts the line over).
    CHECK(tokenEveryCut("sk-ant-oat01-PLACEHOLDER" + std::string(28, 'x') + "\r" + kToken + "\n", kToken));
    // Two runs of the prefix: an example of another length, then the login; an API key, then the login.
    CHECK(tokenEveryCut("e.g. sk-ant-oat01-" + std::string(40, 'x') + "\n" + kToken + "\n", kToken));
    CHECK(tokenEveryCut(kApiKey + "\n" + kToken + "\n", kToken));
    CHECK(scanToken({std::string(1 << 20, 'a') + "\n" + kToken + "\n"}) == kToken);           // 1 MB of junk first
    CHECK(scanToken({"sk-ant-oat01-" + std::string(1 << 20, 'a') + "\n" + kToken + "\n"}) == kToken);
    // A string that is not ended: an ESC that begins anything but ST ends it, and so do CAN and SUB.
    CHECK(tokenEveryCut(E + "]0;title" + E + "[0m" + kToken + "\n", kToken));
    CHECK(tokenEveryCut(E + "]0;title\x18" + kToken + "\n", kToken));
    CHECK(tokenEveryCut(E + "]0;title\x1a" + kToken + "\n", kToken));
    CHECK(tokenEveryCut(E + "Pq" + E + "[2K" + kToken + "\n", kToken));
    // CAN inside a CSI cancels it: what follows is text.
    CHECK(tokenEveryCut(E + "[12\x18" + kToken + "\n", kToken));
    CHECK(tokenEveryCut("\x9b" "0m" + kToken + "\n", kToken));                                  // an 8-bit CSI before

    // A carriage return starts the line over: a token followed by CR and other text was overwritten on screen, and is
    // not taken; CR LF, and escapes after the CR (an erase to the line's end), leave the line standing.
    CHECK(tokenEveryCut(kToken + "\r\n", kToken));
    CHECK(tokenEveryCut(kToken + "\r" + E + "[K\n", kToken));
    CHECK(tokenEveryCut(kToken + "\r\r\n", kToken));
    CHECK(tokenEveryCut("Your token:\r\n" + kToken + "\rStore this token securely.\n", ""));
    CHECK(tokenEveryCut("Your token:\r\n" + kToken + "\r" + E + "[2KStore this token securely.\n", ""));
    // The token after the CR is what the line shows.
    CHECK(tokenEveryCut(other + "\r" + kToken + "\n", kToken));

    // More than one login printed: the last whose line stood, never a joined run.
    CHECK(tokenEveryCut("For example:\r\n" + other + "\r\nYour token:\r\n" + kToken + "\r\n", kToken));
    CHECK(tokenEveryCut(kToken + "\r\n" + other + "\r\n", other));
    CHECK(tokenEveryCut(other + " " + kToken + "\n", kToken));
    {
        sync::TokenScanner s;
        CHECK(scanToken({other + "\n" + kToken + "\n"}, &s) == kToken && s.candidates() == 2);
    }
    // Nothing after finish(): a second finish, or more output, changes nothing.
    {
        sync::TokenScanner s;
        s.feed(kToken + "\n");
        CHECK(s.finish() && s.finish());
        s.feed(other + "\n");
        CHECK(s.take().bytes() == kToken);
    }

    // The URL as the terminal prints it after its first try to open a browser: found whole, at any cut, among other
    // links, once its line stands; a link that is not a sign-in URL with a local redirect is passed over.
    const std::string printed = E + "[2mBrowser didn't open? Use the url below to sign in (c to copy)" + E +
                                "[0m\r\nhttps://docs.example/help hhttps://x\r\n" + E + "[4m" + kUrl + E + "[24m\r\n";
    CHECK(urlEveryCut(printed, kUrl));
    {
        sync::UrlScanner unended("claude");
        CHECK(!unended.feed(kUrl) && !unended.feed(" ") && unended.feed("\n") && unended.take().bytes() == kUrl);
    }
    CHECK(scanUrl({"see https://docs.example/a?state=s and https://claude.com/?redirect_uri=http://evil.example:1/c"
                   "&state=s\n"}).empty());
    // A sign-in shaped URL to a host not on the list is passed over, and the scan goes on to the one that is.
    CHECK(urlEveryCut("https://claude.com.evil.example/cai/oauth/authorize?redirect_uri=http://localhost:9/cb&state=" +
                      kState + "\r\n" + kUrl + "\r\n", kUrl));
    // Every escape ends a URL's run, a colour change too: the URL before it is whole, the text after it is not the
    // URL's; one inside it cuts it, and neither half is a sign-in URL.
    for (const std::string& esc : {E + "(B", E + "[39m", E + "[0m", E + "[2K", E + "[1C", E + "7",
                                   E + "]8;;https://x" + E + "\\"}) {
        CHECK(urlEveryCut(esc + kUrl + esc + "Paste code here\r\n", kUrl));
        CHECK(urlEveryCut(kUrl.substr(0, 30) + esc + kUrl.substr(30) + "\r\n", ""));
    }
    // A string not ended, then the URL: ended by the ESC that begins the CSI, by CAN or by SUB.
    CHECK(urlEveryCut(E + "]0;title" + E + "[0m" + kUrl + "\n", kUrl));
    CHECK(urlEveryCut(E + "]0;title\x18" + kUrl + "\n", kUrl));
    // The second reader's: plain; split; then a colour change and words; inside a hyperlink that shows it too; a
    // lookalike host.
    CHECK(urlEveryCut("Open: " + kUrl + "\r\n", kUrl));
    CHECK(urlEveryCut(kUrl + E + "[39mPaste code here\n", kUrl));
    CHECK(urlEveryCut(E + "]8;;" + kUrl + E + "\\" + kUrl + E + "]8;;" + E + "\\\n", kUrl));
    CHECK(scanUrl({"https://claude.ai.evil.com/oauth?redirect_uri=http%3A%2F%2Flocalhost%3A1%2Fcb&state=s\n"}).empty());
    // A URL inside a hyperlink's hidden part alone is not the terminal's text.
    CHECK(scanUrl({E + "]8;;" + kUrl + E + "\\click here" + E + "]8;;" + E + "\\\n"}).empty());
    // A carriage return starts the line over: a URL overwritten is not taken; CR LF leaves it standing.
    CHECK(urlEveryCut(kUrl + "\r\n", kUrl));
    CHECK(urlEveryCut(kUrl + "\r" + E + "[K\n", kUrl));
    CHECK(urlEveryCut(kUrl + "\rPaste code here\n", ""));
    CHECK(urlEveryCut("https://placeholder\r" + kUrl + "\n", kUrl));
}

// ---------------------------------------------------------------------------------------------------------------------

void codecs() {
    // The three actions on a link of format 5, schema's tables: the claim token, the request, the query (as bytes).
    sync::Action claim;
    claim.kind = sync::ActionKind::SignInClaim;
    claim.request = 4;
    claim.text = "w1";
    sync::Action opened = claim;
    opened.kind = sync::ActionKind::SignInOpened;
    sync::Action cb = claim;
    cb.kind = sync::ActionKind::SignInCallback;
    cb.secret = secret(kCallback);
    sync::Actions up;
    up.add(claim);
    up.add(opened);
    up.add(cb);
    sync::Action signOut;
    signOut.kind = sync::ActionKind::SignOut;
    signOut.session = 17;
    signOut.account = "logout-profile";
    up.add(signOut);
    sync::Action cancel;
    cancel.num = 5;
    cancel.kind = sync::ActionKind::SignInCancel;
    cancel.request = 4;
    cancel.text = "w1";
    up.add(cancel);
    const std::vector<sync::Action> got = sync::Actions::parse(up.init_diff());
    CHECK(got.size() == 5 && got[3].kind == sync::ActionKind::SignOut && got[3].session == 17 &&
          got[3].account == "logout-profile");
    CHECK(got[4].kind == sync::ActionKind::SignInCancel && got[4].request == 4 && got[4].text == "w1");
    CHECK(!holds(sync::describe(got[4]), "w1"));
    CHECK(got[0].kind == sync::ActionKind::SignInClaim && got[0].request == 4 &&
          got[0].text == "w1");
    CHECK(got[1].kind == sync::ActionKind::SignInOpened && got[2].kind == sync::ActionKind::SignInCallback &&
          got[2].secret.bytes() == kCallback);
    CHECK(holds(sync::describe(got[2]), "sign-in 4") && !leaks(sync::describe(got[2])));

    // The offers, schema's SessionsDiff.signins: read back whole by this build, the URL's bytes as they are.
    sync::Sessions s;
    s.setRequests({sync::SecretRequest{7, "a3", "api-key", 0, "nexus", "why"}});
    const std::string before = s.init_diff();
    s.setOffers({sync::SignInOffer{1, "a1", "claude", "w1", "studio", secret(kUrl), false, true},
                 sync::SignInOffer{2, "a2", "claude", "", "studio", {}, false}});
    const std::string after = s.init_diff();
    CHECK(after != before && holds(after, kState));     // the URL rides in the holder's state alone
    sync::Sessions back;
    back.apply_string(after);
    CHECK(back == s && back.offers().size() == 2 && back.offers()[0].url.bytes() == kUrl &&
          back.offers()[0].cancelSupported && !back.offers()[1].cancelSupported && back.offers()[1].opener.empty() && back.requests().size() == 1);
    // Offers gone: the next diff says so.
    sync::Sessions gone = s;
    gone.setOffers({});
    sync::Sessions next = back;
    next.apply_string(gone.diff_from(back));
    CHECK(next.offers().empty() && next == gone);
    // Out of order or twice: refused whole.
    sync::Sessions twice;
    twice.setOffers({sync::SignInOffer{2, "a1", "claude", "", "", {}, false}, sync::SignInOffer{2, "a2", "claude", "", "", {}, false}});
    sync::Sessions reader;
    bool threw = false;
    try {
        reader.apply_string(twice.init_diff());
    } catch (const sync::BadDiff&) {
        threw = true;
    }
    CHECK(threw && reader.offers().empty());
    // No sign-in in a state file: the URL is for one window alone.
    const std::string file = sync::stateFile(s);
    CHECK(!leaks(file) && !holds(file, "w1"));
    sync::Sessions fromFile;
    std::string why;
    CHECK(sync::readStateFile(file, &fromFile, &why) && fromFile.offers().empty() && fromFile.requests().size() == 1);
}

// ---------------------------------------------------------------------------------------------------------------------
// The hub over the server's store, with the runner's hooks recorded.

struct Keeper : sync::SecretKeeper {
    std::map<std::string, std::string> files;
    bool fail = false;
    sync::Kept keep(const std::string& account, const std::string& what, const sync::SecretValue& value,
                    std::string* why) override {
        if (fail) {
            *why = "the disk is full";
            return sync::Kept::Failed;
        }
        files[account + "/" + what] = value.bytes();
        return sync::Kept::Durable;
    }
};

struct Events : sync::SecretEvents {
    std::vector<std::string> lines;
    std::vector<sync::SecretReply> replies;
    void answered(const sync::SecretReply& reply) override { replies.push_back(reply); }
    void logged(const sync::SecretLog& line) override { lines.push_back(line.line()); }
    void signInLogged(const std::string& line) override { lines.push_back(line); }
};

struct Responder : sync::Responder {
    std::vector<std::string> logins;
    sync::SessionInfo defaults(const std::string& aiName) const override {
        return sync::SessionInfo{aiName, sync::kDefaultHarness, "", "", ""};
    }
    std::vector<sync::SessionChange> send(sync::SessionId, const std::string&) override { return {}; }
    std::vector<sync::SessionChange> queue(sync::SessionId, const std::string&) override { return {}; }
    std::vector<sync::SessionChange> stop(sync::SessionId) override { return {}; }
    void sent(sync::SessionId, bool) override {}
    std::vector<std::string> configuredAccounts;     // each session settings change: its account, in order
    void configured(sync::SessionId, const sync::SessionInfo& info) override { configuredAccounts.push_back(info.account); }
    void signedIn(const std::string& account) override { logins.push_back(account); }
};

struct Runner {
    std::vector<std::pair<std::uint64_t, std::string>> started;
    std::vector<std::string> stopped;
    std::vector<std::string> replayed;      // the queries, to check where they went and that they went once
    std::vector<std::string> codes;         // the pasted codes handed to a process: "<id> <account> <code>"
};

// nexus-server as the tests need it: AI f's session 1 on a1; a1 and a2 (claude), a3 (a provider with no in-app
// sign-in); a2 signed in by its file at the start (the probe); sign-in wired to the recorded runner.
struct Server {
    server::DurableStore store;
    std::unique_ptr<sync::Hub> hub;
    Events events;
    Responder responder;
    Runner runner;
    std::uint64_t now = 1000;

    Server(store::MemFs& fs, sync::SecretKeeper& keeper, std::function<bool()> signInTakers = {},
           bool refuseA1 = true, std::function<bool()> windows = [] { return true; },
           const std::string& provider = "claude") {
        std::string why;
        CHECK(store.open(fs, "store", &why));
        hub = std::make_unique<sync::Hub>(store, sync::Limits{}, &responder);
        sync::Action ensure;
        ensure.kind = sync::ActionKind::Ensure;
        ensure.aiName = "f";
        hub->apply(ensure, &why);
        accounts::Registry r;
        r.accounts = {accounts::Account{"a1", provider}, accounts::Account{"a2", "claude"},
                      accounts::Account{"a3", "other"}};
        r.ais = {accounts::AI{"f", {"a1", "a2", "a3"}, "a1"}};
        hub->probeSignInWith([](const accounts::Account& a) { return a.name == "a2"; });
        CHECK(hub->useAccounts(r, nullptr).empty());
        hub->adoptDefaults();
        hub->secretsWith(&keeper, &events, std::move(windows), [this] { return now; });
        sync::SignInHooks hooks;
        hooks.start = [this](std::uint64_t id, const std::string& account) { runner.started.emplace_back(id, account); };
        hooks.stop = [this](const std::string& account) { runner.stopped.push_back(account); };
        hooks.replay = [this](std::uint64_t, const std::string& account, const sync::SignInTarget& t,
                              const sync::SecretValue& q) {
            runner.replayed.push_back(account + " " + std::to_string(t.port) + t.path + " " + q.bytes());
        };
        hooks.code = [this](std::uint64_t id, const std::string& account, const sync::SecretValue& c) {
            runner.codes.push_back(std::to_string(id) + " " + account + " " + c.bytes());
        };
        hooks.takers = std::move(signInTakers);
        hub->signInWith(std::move(hooks), "studio.local");
        // a1 starts refused, as if its vendor refused a turn: the flows these tests drive. A restart refuses nothing
        // (hub_restart_no_card).
        if (refuseA1) hub->reportSignedIn("a1", false);
    }

    std::string transcript(sync::SessionId id) const {
        std::string out;
        if (const sync::StoredSession* s = store.find(id)) {
            for (const sync::EntryRef& e : s->transcript) {
                out += e->text + "\n";
            }
        }
        return out;
    }

    std::uint64_t num = 0;
    bool act(sync::ActionKind kind, std::uint64_t request, const std::string& token, const std::string& value = {}) {
        sync::Action a;
        a.num = ++num;
        a.kind = kind;
        a.request = request;
        a.text = token;
        a.secret = secret(value);
        std::string why;
        return hub->apply(a, &why, "c1");
    }
};

void signOut() {
    store::MemFs fs;
    Keeper k;
    Server s(fs, k);
    std::vector<std::string> removed;
    std::string error;
    s.hub->signOutWith([&](const accounts::Account& account) {
        if (error.empty()) removed.push_back(account.name);
        return error;
    });
    sync::Action a;
    a.session = 1;
    a.kind = sync::ActionKind::SignOut;
    a.account = "a2";
    std::string why;
    auto logout = [&] {
        a.num = ++s.num;
        return s.hub->apply(a, &why, "c1");
    };
    CHECK(!logout() && removed.empty() && holds(why, "selection changed"));
    a.account = "a1";
    CHECK(s.act(sync::ActionKind::SignInClaim, 1, "window"));
    CHECK(!logout() && removed.empty() && holds(why, "open sign-in"));
    s.hub->reportSignedIn("a1", true);
    error = "Login lock is busy.";
    CHECK(!logout() && s.hub->signedIn().count("a1") && holds(s.transcript(1), error));
    error.clear();
    CHECK(logout() && s.store.applied("c1") == a.num);
    CHECK(removed == std::vector<std::string>{"a1"} && !s.hub->signedIn().count("a1") && s.hub->signedIn().count("a2"));
    CHECK(s.hub->state().ais().front().accounts.front().needsSignIn);
    CHECK(holds(s.transcript(1), "Signed out of a1"));
    sync::Action select;
    select.kind = sync::ActionKind::SetAccount;
    select.session = 1;
    select.text = sync::kAutoAccountTarget;
    CHECK(s.hub->apply(select));
    a.account = s.store.find(1)->info.account;
    CHECK(logout() && removed.size() == 2 && removed.back() == a.account);
    select.text = "a3";
    CHECK(s.hub->apply(select));
    a.account = "a3";
    CHECK(!logout() && holds(why, "provider") && removed.size() == 2);
    select.text = "a2";
    CHECK(s.hub->apply(select));
    sync::Action sibling;
    sibling.kind = sync::ActionKind::Create;
    sibling.session = 1;
    sibling.aiName = "f";
    CHECK(s.hub->apply(sibling));
    select.session = 2;
    CHECK(s.hub->apply(select));
    a.account = "a2";
    CHECK(!logout() && holds(why, "another conversation") && removed.size() == 2);

}

// A login switch (models/LoginSwitch.tla): a sign-in claim naming session 1 and another of f's accounts. Session 1 is
// on a1 (no login; its flow 1 offered at the start), a2 signed in by its file.
void hubSwitch() {
    store::MemFs fs;
    Keeper k;
    Server s(fs, k);
    std::string why;
    auto claim = [&](const std::string& account, const std::string& token) {
        sync::Action a;
        a.num = ++s.num;
        a.kind = sync::ActionKind::SignInClaim;
        a.session = 1;
        a.account = account;
        a.text = token;
        return s.hub->apply(a, &why, "c1");
    };
    const auto on = [&] { return s.store.find(1)->info.account; };
    s.responder.configuredAccounts.clear();     // the start's own settling
    CHECK(on() == "a1" && s.hub->signedIn().count("a2") == 1);
    // To a2, signed in already: moved at once, its driver told (configured), no sign-in started.
    CHECK(claim("a2", "w1") && on() == "a2" && s.store.applied("c1") == s.num);
    CHECK(s.runner.started.empty() && s.responder.configuredAccounts == std::vector<std::string>{"a2"});
    // To a1, with no login: its sign-in starts and the session stays on a2 meanwhile.
    CHECK(claim("a1", "w1") && on() == "a2");
    CHECK((s.runner.started == std::vector<std::pair<std::uint64_t, std::string>>{{1, "a1"}}));
    // The sign-in ends with no login (declined on the page): nothing moves, and the session is told so.
    s.hub->signInExited("a1", 1, "it exited 1");
    CHECK(on() == "a2" && s.hub->signedIn().count("a1") == 0 && holds(s.transcript(1), "stays on a2"));
    CHECK(s.responder.configuredAccounts == std::vector<std::string>{"a2"});
    // A later sign-in of a1 by another route does not move it: the switch it asked for ended with that flow.
    s.hub->reportSignedIn("a1", true);
    CHECK(on() == "a2");
    s.hub->reportSignedIn("a1", false);
    // Asked again, and this time signed in: the session moves to a1 once, as the login lands.
    CHECK(claim("a1", "w2") && on() == "a2" && s.runner.started.size() == 2);
    s.hub->reportSignedIn("a1", true);
    CHECK(on() == "a1" && (s.responder.configuredAccounts == std::vector<std::string>{"a2", "a1"}));
    // Not one of f's accounts, nor a claim with no token: refused, nothing moves.
    CHECK(!claim("nobody", "w3") && on() == "a1");
    CHECK(!claim("a2", "") && on() == "a1");
    // a3's provider has no in-app sign-in: no switch through it.
    CHECK(!claim("a3", "w3") && on() == "a1");
}

// A sign-in refused is told in the server log, never in a conversation (Glenn, 2026-12-04, of "Could not sign in to
// …: …": "remove arll these, log only."; AGENTS.md "The server writes nothing of its own into a conversation"). The
// one line kept is the switch that did not happen, in the session that asked for it, with a cause of its own (silent,
// the person believes the work moved). Red with tellAccount planted back in Hub::signInEnrolled, the old "Could not
// sign in" cause given to dropSwitches, or a note written into a session in Hub::signInExited.
void hubSignInRefusalsLogOnly() {
    // Claude reported no identity for a1 (Hub::signInEnrolled): session 1, on a2, was waiting to switch to a1.
    {
        store::MemFs fs;
        Keeper k;
        Server s(fs, k);
        std::vector<std::string> logged;
        s.hub->quietLogWith([&](const std::string& l) { logged.push_back(l); });
        s.hub->identityWith([](const accounts::Account&) { return std::string(); });
        std::string why;
        auto claim = [&](const std::string& account) {
            sync::Action a;
            a.num = ++s.num;
            a.kind = sync::ActionKind::SignInClaim;
            a.session = 1;
            a.account = account;
            a.text = "w1";
            return s.hub->apply(a, &why, "c1");
        };
        CHECK(claim("a2") && s.store.find(1)->info.account == "a2");
        CHECK(claim("a1") && s.hub->switchesWaiting().count("a1") == 1);
        const auto flow = s.hub->signIns().flowOf("a1");
        CHECK(flow.has_value());
        if (!flow) return;
        s.hub->signInEnrolled("a1", "claude", flow->first);
        CHECK(s.hub->signedIn().count("a1") == 0 && s.store.find(1)->info.account == "a2");
        CHECK(s.hub->switchesWaiting().count("a1") == 0);
        CHECK(!holds(s.transcript(1), "Could not sign in"));
        CHECK(holds(s.transcript(1), "The sign-in to a1 was refused (Claude did not report who signed in); this "
                                     "conversation stays on a2.\n"));
        CHECK((logged == std::vector<std::string>{
            "account a1: Could not sign in to a1: Claude did not report who signed in"}));
    }
    // A sign-in to an account with an email that ended without its login (Hub::signInExited): nothing is said in
    // the session on it.
    {
        store::MemFs fs;
        Keeper k;
        Server s(fs, k);
        accounts::Registry r;
        accounts::Account withEmail{"a1", "claude"};
        withEmail.email = "a1@example.test";
        r.accounts = {withEmail, accounts::Account{"a2", "claude"}, accounts::Account{"a3", "other"}};
        r.ais = {accounts::AI{"f", {"a1", "a2", "a3"}, "a1"}};
        CHECK(s.hub->useAccounts(r, nullptr).empty());
        CHECK(s.store.find(1)->info.account == "a1");
        std::string said;
        CHECK(s.hub->requestSignIn("a1", &said));
        const auto own = s.hub->signIns().flowOf("a1");
        CHECK(own.has_value());
        if (!own) return;
        CHECK(s.act(sync::ActionKind::SignInClaim, own->first, "w1"));
        const std::string refused = "You signed in to Claude as other@example.test, and no account here has that email.";
        s.hub->signInExited("a1", own->first, refused);
        CHECK(!holds(s.transcript(1), "Could not sign in") && !holds(s.transcript(1), "other@example.test"));
        CHECK(std::find(s.events.lines.begin(), s.events.lines.end(),
                        "account a1: Could not sign in to a1@example.test. " + refused) != s.events.lines.end());
    }
}

// The person signed in as another of the AI's accounts than the one the sign-in was started for (Glenn, 2026-12-01:
// "nexus says 'sign in with this account', i go to the browser and sign in to that account. the end." and "Stop with
// the silly cross-account shit."). The login is that account's and the helper kept it there: that account is signed
// in, the conversation that asked moves to it, and nothing is refused or said to have not finished.
void hubEnrolledAs() {
    store::MemFs fs;
    Keeper k;
    Server s(fs, k);
    std::string why;
    auto claim = [&](const std::string& account, const std::string& token) {
        sync::Action a;
        a.num = ++s.num;
        a.kind = sync::ActionKind::SignInClaim;
        a.session = 1;
        a.account = account;
        a.text = token;
        return s.hub->apply(a, &why, "c1");
    };
    const auto on = [&] { return s.store.find(1)->info.account; };
    // The session goes to a2, which is signed in, then asks for a1, which is not: a1's sign-in starts.
    CHECK(claim("a2", "w1") && on() == "a2");
    CHECK(claim("a1", "w1") && on() == "a2" && s.runner.started.size() == 1);
    const auto flow = s.hub->signIns().flowOf("a1");
    CHECK(flow.has_value());
    if (!flow) return;
    const std::size_t logins = s.responder.logins.size();
    // Another flow's id, another provider, an account that is not there, or the asked account itself: nothing.
    s.hub->signInEnrolledAs("a1", "a2", "claude", flow->first + 7);
    s.hub->signInEnrolledAs("a1", "a2", "codex", flow->first);
    CHECK(s.hub->signIns().live("a1") && s.responder.logins.size() == logins);
    // The browser came back as a2: a2 holds the login. a1's flow ends, a2 is the one signed in, and the session that
    // was waiting on a1 is on a2. No word of a failure in the conversation.
    s.hub->signInEnrolledAs("a1", "a2", "claude", flow->first);
    CHECK(s.hub->signedIn().count("a2") == 1 && s.hub->signedIn().count("a1") == 0);
    CHECK(on() == "a2" && s.hub->switchesWaiting().count("a1") == 0);
    CHECK(s.hub->signIns().stateOf(flow->first) == sync::SignInState::Failed);
    CHECK(!holds(s.transcript(1), "did not finish") && !holds(s.transcript(1), "stays on"));
    CHECK(!holds(s.transcript(1), "Could not sign in"));
    CHECK(s.responder.logins.size() == logins + 1 && s.responder.logins.back() == "a2");

    // A session sitting on the asked account, which has no login, moves too: here the browser gives a2 while the
    // session is on a1.
    store::MemFs fs2;
    Keeper k2;
    Server t(fs2, k2);
    const auto at = [&] { return t.store.find(1)->info.account; };
    CHECK(at() == "a1" && t.hub->signedIn().count("a1") == 0);
    std::string said;
    CHECK(t.hub->requestSignIn("a1", &said));
    auto own = t.hub->signIns().flowOf("a1");
    CHECK(own.has_value());
    if (!own) return;
    CHECK(t.act(sync::ActionKind::SignInClaim, own->first, "w1"));
    t.hub->signInEnrolledAs("a1", "a2", "claude", own->first);
    CHECK(at() == "a2" && t.hub->signedIn().count("a2") == 1);
    CHECK(!holds(t.transcript(1), "did not finish") && !holds(t.transcript(1), "Could not sign in"));

    // The login could not be read back under the account it belongs to: the sign-in ends as a failure that says so,
    // and nothing moves.
    store::MemFs fs3;
    Keeper k3;
    Server u(fs3, k3);
    u.hub->probeSignInWith([](const accounts::Account&) { return false; });
    u.hub->reportSignedIn("a2", false);
    CHECK(u.hub->requestSignIn("a1", &said));
    auto lost = u.hub->signIns().flowOf("a1");
    CHECK(lost.has_value());
    if (!lost) return;
    CHECK(u.act(sync::ActionKind::SignInClaim, lost->first, "w1"));
    u.hub->signInEnrolledAs("a1", "a2", "claude", lost->first);
    CHECK(u.store.find(1)->info.account == "a1" && u.hub->signedIn().empty());
    CHECK(u.hub->signIns().stateOf(lost->first) == sync::SignInState::Failed);
}

void cancelEnrollment() {
    store::MemFs fs;
    Keeper k;
    Server s(fs, k);
    CHECK(s.hub->state().offers().front().cancelSupported);
    CHECK(s.act(sync::ActionKind::SignInClaim, 1, "w1"));
    CHECK(s.act(sync::ActionKind::SignInCancel, 1, "w2"));
    CHECK(s.act(sync::ActionKind::SignInCancel, 99, "w1"));
    CHECK(s.runner.stopped.empty());
    CHECK(s.act(sync::ActionKind::SignInCancel, 1, "w1"));
    CHECK(s.runner.stopped == std::vector<std::string>{"a1"});
    CHECK(s.hub->signIns().stateOf(1) == sync::SignInState::Cancelling);
    // Its process still runs while the cancel drains: no deadline is kept for it, but it is running, and a swap
    // waits for it (server.cpp swapPoint; models/SwapPoint.tla ExecDropsNothing).
    CHECK(!s.hub->signInDeadline().has_value());
    CHECK(s.hub->signInProcessRuns());
    CHECK(s.hub->stateFor("w1").offers().front().opener == "w1");
    CHECK(s.hub->state().offers().front().url.empty());
    CHECK(s.act(sync::ActionKind::SignInCancel, 1, "w1"));
    CHECK(s.runner.stopped.size() == 1);
    s.hub->signInExited("a1", 1, "stopped");
    CHECK(s.hub->signIns().stateOf(1) == sync::SignInState::Cancelled);
    CHECK(!s.hub->signInProcessRuns());
    const auto id = s.hub->state().offers().front().id;
    CHECK(id != 1);
    CHECK(s.act(sync::ActionKind::SignInClaim, id, "w1"));
    s.hub->signInUrl("a1", id, secret(kUrl));
    CHECK(s.act(sync::ActionKind::SignInOpened, id, "w1"));
    CHECK(s.act(sync::ActionKind::SignInCallback, id, "w1", kCallback));
    CHECK(s.act(sync::ActionKind::SignInCancel, id, "w1"));
    CHECK(s.runner.stopped.size() == 1);
    CHECK(s.hub->signIns().stateOf(id) == sync::SignInState::CallbackForwarded);
}

void hub() {
    cancelEnrollment();
    store::MemFs fs;
    Keeper k;
    {
        Server s(fs, k);
        // At the start: a1 has no login, so a flow (id 1, durable) is offered; a2 is signed in; a3 signs in by paste.
        const std::vector<sync::SignInOffer>& o = s.hub->state().offers();
        CHECK(o.size() == 1 && o[0].id == 1 && o[0].account == "a1" && o[0].host == "studio.local");
        CHECK(s.store.applied(sync::kSignInIdsClient) == 1 && s.runner.started.empty());
        // The card asks; nothing is written into the session (AGENTS.md), the server log has it.
        CHECK(s.hub->state().requests().empty() && !holds(s.transcript(1), "a1 needs signing in"));
        CHECK(std::find(s.events.lines.begin(), s.events.lines.end(), "account a1: " + sync::signInNeededNotice("a1")) !=
              s.events.lines.end());
        // Session refreshes (the drivers setting activity at startup, a connecting window ensuring an AI's session)
        // keep the live offers intact in state() and stateFor().
        CHECK(s.hub->setActivity(1, sync::Activity::Down));
        {
            sync::Action ensureOther;
            ensureOther.num = ++s.num;
            ensureOther.kind = sync::ActionKind::Ensure;
            ensureOther.aiName = "g";
            std::string why;
            CHECK(s.hub->apply(ensureOther, &why, "c1"));
        }
        CHECK(s.hub->state().offers().size() == 1 && s.hub->state().offers()[0].id == 1);
        CHECK(s.hub->stateFor("w1").offers().size() == 1 && s.hub->stateFor("w1").offers()[0].id == 1);
        // A driver's no-credential, an AI's ask: the flow is live, nothing more is minted.
        s.hub->reportSignedIn("a1", false);
        std::string said;
        CHECK(s.hub->requestSignIn("a1", &said) && holds(said, "needs sign-in") && !leaks(said));
        CHECK(s.store.applied(sync::kSignInIdsClient) == 1);
        CHECK(s.hub->requestSignIn("a2", &said) && said == "signed in");
        CHECK(!s.hub->requestSignIn("a3", &said) && holds(said, "does not sign in"));
        CHECK(!s.hub->requestSignIn("nobody", &said) && holds(said, "no account nobody"));
        CHECK(!s.hub->requestSignIn("../a1", &said) && !holds(said, "../a1"));
        // The window claims: the process starts, once; a second window's claim starts nothing.
        CHECK(s.act(sync::ActionKind::SignInClaim, 1, "w1"));
        CHECK(s.act(sync::ActionKind::SignInClaim, 1, "w2"));
        CHECK((s.runner.started == std::vector<std::pair<std::uint64_t, std::string>>{{1, "a1"}}));
        CHECK(s.store.applied("c1") == s.num);
        // The URL: in the claiming window's state alone; never in state(), the other window's, or a state file.
        s.hub->signInUrl("a1", 1, secret(kUrl));
        CHECK(s.hub->state().offers()[0].url.empty() && s.hub->state().offers()[0].opener == sync::kSignInHeldBy);
        // No window learns another's claim token: the other window sees the flow held, by nobody it can name.
        CHECK(s.hub->stateFor("w1").offers()[0].opener == "w1" && s.hub->stateFor("w2").offers()[0].opener == sync::kSignInHeldBy);
        CHECK(s.hub->stateFor("w1").offers()[0].url.bytes() == kUrl);
        CHECK(s.hub->stateFor("w2").offers()[0].url.empty() && s.hub->stateFor("").offers()[0].url.empty());
        // Streaming text or notices in sessions while the URL is out keep the offer and its per-window URL isolation.
        CHECK(s.hub->setOpen(1, "growing text"));
        s.hub->tellAccount("a2", "a2 notice");
        CHECK(s.hub->state().offers().size() == 1 && s.hub->state().offers()[0].url.empty() &&
              s.hub->state().offers()[0].opener == sync::kSignInHeldBy);
        CHECK(s.hub->stateFor("w1").offers().size() == 1 && s.hub->stateFor("w1").offers()[0].url.bytes() == kUrl &&
              s.hub->stateFor("w1").offers()[0].opener == "w1");
        CHECK(s.hub->stateFor("w2").offers().size() == 1 && s.hub->stateFor("w2").offers()[0].url.empty() &&
              s.hub->stateFor("w2").offers()[0].opener == sync::kSignInHeldBy);
        CHECK(!leaks(sync::stateFile(s.hub->stateFor("w1"))));
        // Opened, a stray callback dropped, the matching one replayed once to the URL's redirect.
        CHECK(s.act(sync::ActionKind::SignInOpened, 1, "w1"));
        CHECK(s.act(sync::ActionKind::SignInCallback, 1, "w1", "code=" + kCode + "&state=" + kOtherState));
        CHECK(s.act(sync::ActionKind::SignInCallback, 1, "w2", kCallback));
        CHECK(s.runner.replayed.empty());
        CHECK(s.act(sync::ActionKind::SignInCallback, 1, "w1", kCallback));
        CHECK(s.act(sync::ActionKind::SignInCallback, 1, "w1", kCallback));
        CHECK(s.runner.replayed == std::vector<std::string>{"a1 54545/callback " + kCallback});
        // An API key printed: refused, the process ended, a fresh flow (id 2) for the next show.
        s.hub->signInPrinted("a1", secret(kApiKey));
        CHECK(k.files.empty() && s.hub->signedIn().count("a1") == 0);
        CHECK(s.hub->signIns().stateOf(1) == sync::SignInState::Failed && !s.runner.stopped.empty());
        CHECK(s.hub->state().offers().size() == 1 && s.hub->state().offers()[0].id == 2);
        // The second flow, through to the token: stored, signed in, its drivers told, the offers empty.
        CHECK(s.act(sync::ActionKind::SignInClaim, 2, "w2"));
        s.hub->signInUrl("a1", 2, secret(kUrl));
        s.hub->signInPrinted("a1", secret(kToken));
        CHECK(k.files["a1/oauth-token"] == kToken && s.hub->signedIn().count("a1") == 1);
        CHECK(s.responder.logins == std::vector<std::string>{"a1"} && s.hub->state().offers().empty());
        CHECK(s.hub->signIns().stateOf(2) == sync::SignInState::Captured && s.events.replies.empty());
        CHECK(s.hub->requestSignIn("a1", &said) && said == "signed in");
        CHECK(!holds(s.transcript(1), "from the browser's sign-in was stored"));   // the log only
        // A login printed after its flow ended, with no flow live: stored all the same (the person signed in).
        k.files.clear();
        s.hub->signInPrinted("a1", secret(kToken));
        CHECK(k.files["a1/oauth-token"] == kToken && s.hub->signedIn().count("a1") == 1 &&
              s.hub->state().offers().empty());
        // The login lost: a fresh flow, id 3; the window that claimed it goes; another takes it over, nothing starts.
        s.hub->reportSignedIn("a1", false);
        CHECK(s.hub->state().offers().size() == 1 && s.hub->state().offers()[0].id == 3);
        const std::size_t starts = s.runner.started.size();
        CHECK(s.act(sync::ActionKind::SignInClaim, 3, "w1"));
        s.hub->signInWindowGone("w1");
        CHECK(s.hub->state().offers()[0].opener.empty());
        CHECK(s.act(sync::ActionKind::SignInClaim, 3, "w2"));
        CHECK(s.runner.started.size() == starts + 1 && s.hub->stateFor("w2").offers()[0].opener == "w2");
        // Its deadline: expired, its process ended, flow 4 offered.
        s.now += sync::kSignInDeadlineMs;
        s.hub->expireSignIns();
        CHECK(s.hub->signIns().stateOf(3) == sync::SignInState::Expired && s.hub->state().offers()[0].id == 4);
        // One chance: the disk fails as the token arrives; the login is held, the account needs nothing more, and is
        // signed in once a retry writes it.
        CHECK(s.act(sync::ActionKind::SignInClaim, 4, "w2"));
        k.files.clear();
        k.fail = true;
        s.hub->signInPrinted("a1", secret(kToken));
        CHECK(k.files.empty() && s.hub->secrets().holding().size() == 1 && s.hub->state().offers().empty());
        CHECK(s.hub->state().requests().empty() && s.hub->signedIn().count("a1") == 0);
        CHECK(!holds(s.transcript(1), "nothing needs signing in again"));   // nothing needed: the log only
        s.hub->reportSignedIn("a1", false);
        CHECK(s.hub->state().offers().empty() && s.store.applied(sync::kSignInIdsClient) == 4);
        CHECK(s.hub->requestSignIn("a1", &said) && holds(said, "being stored"));
        k.fail = false;
        s.now += sync::kSecretRetryFirstMs;
        s.hub->retrySecrets();
        CHECK(k.files["a1/oauth-token"] == kToken && s.hub->signedIn().count("a1") == 1);
        // A flow live at the end: dropped, its process ended.
        s.hub->reportSignedIn("a1", false);
        CHECK(s.act(sync::ActionKind::SignInClaim, 5, "w2"));
        s.runner.stopped.clear();
        s.hub->dropSignIns();
        CHECK(s.runner.stopped == std::vector<std::string>{"a1"} && s.hub->state().offers().empty());
        // Nothing the hub said gives anything away.
        for (const std::string& l : s.events.lines) {
            CHECK(!leaks(l));
        }
        CHECK(!leaks(s.transcript(1)));
    }
    {
        // A restart over the same store: ids go on from the store's counter, never reused.
        Server s(fs, k);
        CHECK(s.hub->state().offers().size() == 1 && s.hub->state().offers()[0].id == 6);
    }
    {
        // A hub with no sign-in wired: the actions are counted and dropped, and a claude account is asked for by paste.
        store::MemFs other;
        server::DurableStore store;
        std::string why;
        CHECK(store.open(other, "store", &why));
        sync::Hub h(store);
        accounts::Registry r;
        r.accounts = {accounts::Account{"a1", "claude"}};
        CHECK(h.useAccounts(r, nullptr).empty());
        Keeper k2;
        Events ev;
        h.secretsWith(&k2, &ev, [] { return true; }, [] { return std::uint64_t{1000}; });
        sync::Action a;
        a.num = 1;
        a.kind = sync::ActionKind::SignInClaim;
        a.request = 1;
        a.text = "w1";
        CHECK(!h.apply(a, &why, "c1") && holds(why, "dropped") && store.applied("c1") == 1);
        h.reportSignedIn("a1", false);
        CHECK(h.state().requests().size() == 1 && h.state().offers().empty());
    }
}

// Owner, 2026-11-30: "Stop false signing in please. That's the bug." An account is signed in unless its vendor refused
// a turn for it in this run: after a restart (or a swap, or a reload) the server has heard nothing yet, and that is
// never a reason to show a sign-in card, offer a flow or refuse a prompt. a1 is stored with no login the probe sees;
// the restart offers nothing, the card is not up, the AI's first turn goes; only the vendor's refusal of a turn asks,
// and even then nothing starts until a window claims.
void hub_restart_no_card() {
    store::MemFs fs;
    Keeper k;
    { Server first(fs, k); }
    Server s(fs, k, {}, false);   // the restart: the same store, a new hub that has heard from no driver
    CHECK(s.hub->state().offers().empty() && s.runner.started.empty());
    CHECK(!s.hub->state().ais().front().accounts.front().needsSignIn);
    sync::Action prompt;
    prompt.kind = sync::ActionKind::Send;
    prompt.session = 1;
    prompt.text = "hi";
    prompt.num = ++s.num;
    std::string why;
    CHECK(s.hub->apply(prompt, &why, "c1"));
    CHECK(!holds(s.transcript(1), "Sign in to"));
    CHECK(!s.hub->state().ais().front().accounts.front().needsSignIn && s.hub->state().offers().empty());
    // The vendor refused the turn for its login: now, and only now, the card is up and a flow waits for a claim.
    s.hub->reportSignedIn("a1", false);
    CHECK(s.hub->state().ais().front().accounts.front().needsSignIn);
    CHECK(s.hub->state().offers().size() == 1 && s.runner.started.empty());
    // Signed in again: the card goes.
    s.hub->reportSignedIn("a1", true);
    CHECK(!s.hub->state().ais().front().accounts.front().needsSignIn);
}

// A session's account choice asks for no sign-in (2026-12-04: stella's session 2 was moved to codex-main, which had
// never been refused; the choice itself logged "sign-in 118: codex-main: needed" and put the card up). An account its
// vendor has not refused in this run counts as signed in, chosen or not; only a refused turn asks (models/SignIn.tla
// Select, NeedOnlyAfterRefusal). The selection stands, and the session stays on what the person chose.
void hub_select_no_card() {
    store::MemFs fs;
    Keeper k;
    Server s(fs, k, {}, false);   // nothing refused: a1's login unknown, a2's found by the probe
    CHECK(s.store.find(1) && s.store.find(1)->info.account == "a1");
    std::string why;
    sync::Action select;
    select.kind = sync::ActionKind::SetAccount;
    select.session = 1;
    select.text = "a2";
    select.num = ++s.num;
    CHECK(s.hub->apply(select, &why, "c1"));
    select.text = "a1";             // back to the account nothing has heard from: still no card
    select.num = ++s.num;
    CHECK(s.hub->apply(select, &why, "c1"));
    CHECK(s.store.find(1)->info.account == "a1");
    CHECK(s.hub->state().offers().empty() && !s.hub->signIns().live("a1") && s.runner.started.empty());
    CHECK(!s.hub->state().ais().front().accounts.front().needsSignIn);
    CHECK(!holds(s.transcript(1), "needs signing in"));
    // Its vendor refuses a turn on a1: now the card is up, and the session is still on a1.
    s.hub->reportSignedIn("a1", false);
    CHECK(s.hub->state().offers().size() == 1 && s.store.find(1)->info.account == "a1");
    // A choice away from it (a2, signed in) mints nothing more: a1's one flow stays.
    select.text = "a2";
    select.num = ++s.num;
    CHECK(s.hub->apply(select, &why, "c1"));
    CHECK(s.store.find(1)->info.account == "a2" && s.hub->state().offers().size() == 1);
}

// A provider confirms an account through its own durable receipt. A returned process or another account's
// completed enrollment cannot sign it in. Choosing an on-use account starts the first flow.
void codexPickerChecksEnrollment() {
    store::MemFs fs;
    Keeper keeper;
    Server s(fs, keeper, {}, false);
    auto registry = *s.hub->accounts();
    registry.accounts.push_back(accounts::Account{"work", "codex"});
    registry.ais.front().accounts.push_back("work");
    bool saved = true;
    s.hub->probeSignInWith([&](const accounts::Account& a) { return a.name == "work" && saved; });
    s.hub->useAccounts(registry, nullptr);
    CHECK(s.hub->signedIn().contains("work") && s.hub->state().offers().empty());
    saved = false;  // removed after the server published its roster
    sync::Action pick;
    pick.kind = sync::ActionKind::SetAccount;
    pick.session = 1;
    pick.account = "a1";
    pick.text = "work";
    pick.num = ++s.num;
    CHECK(s.hub->apply(pick, nullptr, "picker"));
    CHECK(s.store.find(1)->info.account == "a1" && s.hub->signIns().live("work"));
    CHECK(s.hub->state().ais().front().accounts.back().needsSignIn && s.runner.started.empty());
    sync::Action claim;
    claim.kind = sync::ActionKind::SignInClaim;
    claim.session = 1;
    claim.aiName = "f";
    claim.account = "work";
    claim.text = "picker";
    claim.num = ++s.num;
    CHECK(s.hub->apply(claim, nullptr, "picker") && s.runner.started.size() == 1);
    CHECK(s.store.find(1)->info.account == "a1");
    if (s.runner.started.empty()) return;
    saved = true;
    s.hub->signInEnrolled("work", "codex", s.runner.started.front().first);
    pick.num = ++s.num;
    CHECK(s.hub->apply(pick, nullptr, "picker") && s.store.find(1)->info.account == "work");
    CHECK(s.runner.started.size() == 1 && !s.hub->signIns().live("work"));
}

void hub_slot_enrollment() {
    store::MemFs fs;
    Keeper keeper;
    Server s(fs, keeper);
    auto registry = *s.hub->accounts();
    accounts::Account extra{"alternate", "codex"};
    extra.signInOnUse = true;
    registry.accounts.push_back(extra);
    accounts::Account spare{"spare", "codex"};
    spare.signInOnUse = true;
    registry.accounts.push_back(spare);
    registry.ais.push_back(accounts::AI{"reviewer", {extra.name, spare.name}, extra.name});
    s.hub->useAccounts(registry, nullptr);
    CHECK(!s.hub->signIns().live(extra.name));
    // Never refused, so no card: unknown is signed in (the owner, 2026-11-30). A claim still enrolls it.
    CHECK(!s.hub->state().ais().back().accounts.front().needsSignIn);
    sync::Action ensure;
    ensure.kind = sync::ActionKind::Ensure;
    ensure.aiName = "reviewer";
    std::string why;
    CHECK(s.hub->apply(ensure, &why));
    CHECK(!s.hub->signIns().live(extra.name));
    sync::Action claim;
    claim.kind = sync::ActionKind::SignInClaim;
    claim.text = "w1";
    claim.session = 1; // another open session, still on its own account
    claim.account = extra.name;
    CHECK(!s.hub->apply(claim, &why) && !s.hub->signIns().live(extra.name));
    auto slot = claim;
    slot.account = spare.name;
    slot.aiName = "reviewer";
    CHECK(!s.hub->apply(slot, &why));
    slot.session = 2;
    slot.aiName = "different-ai";
    CHECK(!s.hub->apply(slot, &why));
    slot.aiName = "reviewer";
    CHECK(s.hub->apply(slot, &why) && s.hub->signIns().live(spare.name));
    CHECK(s.hub->state().find(2)->info.account == extra.name);
    s.hub->reportSignedIn(spare.name, true);
    CHECK(s.hub->state().find(2)->info.account == extra.name);
}

void hub_enrolled() {
    store::MemFs fs;
    Keeper keeper;
    Server s(fs, keeper);
    auto registry = *s.hub->accounts();
    accounts::Account extra{"alternate", "codex"};
    extra.signInOnUse = true;
    registry.accounts.push_back(extra);
    registry.ais.push_back(accounts::AI{"reviewer", {extra.name}, extra.name});
    s.hub->useAccounts(registry, nullptr);
    CHECK(!s.hub->signIns().live(extra.name));
    // Never refused, so no card: unknown is signed in (the owner, 2026-11-30). A claim still enrolls it.
    CHECK(!s.hub->state().ais().back().accounts.front().needsSignIn);
    sync::Action ensure;
    ensure.kind = sync::ActionKind::Ensure;
    ensure.aiName = "reviewer";
    std::string why;
    CHECK(s.hub->apply(ensure, &why));
    CHECK(!s.hub->signIns().live(extra.name));
    sync::Action claim;
    claim.kind = sync::ActionKind::SignInClaim;
    claim.text = "w1";
    claim.session = 1; // another open session, still on its own account
    claim.account = extra.name;
    CHECK(!s.hub->apply(claim, &why) && !s.hub->signIns().live(extra.name));
    claim.session = 2;
    claim.num = 1;
    CHECK(s.hub->apply(claim, &why, "picker"));
    sync::Sessions updated;
    updated.apply_string(s.hub->stateFor("w1", "picker").init_diff());
    CHECK(updated.nextAction() == 2 && updated.find(2) && updated.find(2)->info.account == extra.name);
    CHECK(s.hub->stateFor("w2", "another").nextAction() == 1);
    CHECK(s.hub->apply(claim, &why) && s.runner.started.size() == 1);
    const auto flow = s.hub->signIns().flowOf(extra.name);
    CHECK(flow.has_value());
    if (!flow) return;
    s.hub->signInEnrolled(extra.name, "grok", flow->first);
    s.hub->signInEnrolled(extra.name, extra.provider, flow->first + 1);
    s.hub->signInPrinted(extra.name, secret(kToken));
    CHECK(s.hub->signIns().stateOf(flow->first) == sync::SignInState::Started);
    CHECK(s.hub->signedIn().count(extra.name) == 0 && keeper.files.empty());
    s.hub->signInEnrolled(extra.name, extra.provider, flow->first);
    CHECK(s.hub->signIns().stateOf(flow->first) == sync::SignInState::Failed);
    const auto again = s.hub->signIns().flowOf(extra.name);
    CHECK(again.has_value());
    if (!again) return;
    CHECK(s.act(sync::ActionKind::SignInClaim, again->first, "w1"));
    s.hub->probeSignInWith([&](const accounts::Account& a) { return a.name == extra.name; });
    s.hub->signInEnrolled(extra.name, extra.provider, again->first);
    CHECK(s.hub->signedIn().count(extra.name) == 1 && !s.hub->signIns().live(extra.name));
    CHECK(s.responder.logins == std::vector<std::string>{extra.name});
    CHECK(!s.hub->state().ais().back().accounts.front().needsSignIn);
    // A configured Claude email requires a fresh provider grant on reload, even when the account already worked.
    auto& named = registry.accounts[1];
    named.email = "personal@example.test";
    s.hub->probeSignInWith([](const accounts::Account&) { return false; });
    s.hub->useAccounts(registry, nullptr);
    CHECK(!s.hub->signedIn().contains(named.name));
    // No flow until a turn on the retired login is refused: a reload alone asks for nothing.
    CHECK(!s.hub->signIns().flowOf(named.name));
    s.hub->reportSignedIn(named.name, false);
    const auto waiting = s.hub->signIns().flowOf(named.name);
    CHECK(waiting);
    if (!waiting) return;
    s.hub->reportSignedIn(named.name, true);
    s.hub->signInPrinted(named.name, secret(kToken));
    CHECK(!s.hub->askSecret({}, named.name, "oauth-token", "Paste login", &why));
    CHECK(keeper.files.empty() && !s.hub->signedIn().contains(named.name));
    CHECK(s.act(sync::ActionKind::SignInClaim, waiting->first, "w1"));
    named.email = "new@example.test";
    s.hub->useAccounts(registry, nullptr);
    CHECK(s.hub->signIns().stateOf(waiting->first) == sync::SignInState::Dropped);
    // The new email is a new login, unknown: no flow until a turn on it is refused.
    CHECK(!s.hub->signIns().flowOf(named.name));
    s.hub->reportSignedIn(named.name, false);
    const auto replacement = s.hub->signIns().flowOf(named.name);
    CHECK(replacement && replacement->first != waiting->first);
    if (!replacement) return;
    s.hub->probeSignInWith([](const accounts::Account& a) { return a.email == "new@example.test"; });
    s.hub->signInEnrolled(named.name, "claude", waiting->first);
    CHECK(!s.hub->signedIn().contains(named.name));
    CHECK(s.act(sync::ActionKind::SignInClaim, replacement->first, "w1"));
    s.hub->signInEnrolled(named.name, "claude", replacement->first);
    CHECK(s.hub->signedIn().contains(named.name) && s.responder.logins.back() == named.name);
    sync::Action move;
    move.kind = sync::ActionKind::SetAccount;
    move.session = 1;
    move.text = named.name;
    CHECK(s.hub->apply(move, &why));
    sync::Action prompt;
    prompt.kind = sync::ActionKind::Send;
    prompt.session = 1;
    prompt.text = "fixture";
    s.hub->probeSignInWith([](const accounts::Account&) { return false; });
    CHECK(!s.hub->apply(prompt, &why) && why.find(named.email) != std::string::npos);
    CHECK(!s.hub->signedIn().contains(named.name));

    registry.accounts.back().provider = "grok";
    s.hub->probeSignInWith([](const accounts::Account&) { return false; });
    s.hub->useAccounts(registry, nullptr);
    CHECK(s.hub->signedIn().count(extra.name) == 0);
}

// A driver's "no credential" on a verified Claude account whose store the server can renew: the server checks the login
// (a renewal now) before anyone is asked to sign in, and the account stays signed in meanwhile. Only the check's
// verdict (needsSignIn) or a server that does not check signs it out (docs/secrets.md "Renewing a Claude login").
void hub_check_login() {
    store::MemFs fs;
    Keeper keeper;
    Server s(fs, keeper);
    auto registry = *s.hub->accounts();
    accounts::Account verified{"work", "claude"};
    verified.email = "work@example.test";
    registry.accounts.push_back(verified);
    registry.ais.push_back(accounts::AI{"reviewer", {verified.name}, verified.name});
    s.hub->probeSignInWith([](const accounts::Account& a) { return a.name == "work"; });
    std::vector<std::string> checked;
    bool renewable = true;
    s.hub->checkLoginWith([&](const accounts::Account& a) {
        checked.push_back(a.name);
        return renewable;
    });
    s.hub->useAccounts(registry, nullptr);
    CHECK(s.hub->signedIn().contains(verified.name));
    s.hub->reportSignedIn(verified.name, false);
    CHECK(checked == std::vector<std::string>{verified.name});
    CHECK(s.hub->signedIn().contains(verified.name) && !s.hub->signIns().live(verified.name));
    CHECK(!s.hub->state().ais().back().accounts.front().needsSignIn);
    // The check's verdict: the login is gone; the person is asked to sign in.
    s.hub->needsSignIn(verified.name, "Anthropic ended work's login. Sign in to continue.");
    CHECK(!s.hub->signedIn().contains(verified.name));
    CHECK(s.hub->state().ais().back().accounts.front().needsSignIn);
    // Refused again, with no renewal to try (the server said so): signed out, asked, as before.
    s.hub->reportSignedIn(verified.name, true);
    renewable = false;
    s.hub->reportSignedIn(verified.name, false);
    CHECK(checked.size() == 2 && !s.hub->signedIn().contains(verified.name));
    CHECK(s.hub->state().ais().back().accounts.front().needsSignIn);
}

// A login printed late: the deadline passes while the browser is sent back (the callback forwarded, the process told
// to end), and the process prints its login in the grace before it ends. Stored, the account signed in, the flow made
// for the next show dropped: never a second sign-in (models/SignIn.tla Print's late branch, EveryPrintTaken). An API
// key printed late is dropped, and changes nothing.
void hub_late() {
    store::MemFs fs;
    Keeper k;
    Server s(fs, k);
    CHECK(s.act(sync::ActionKind::SignInClaim, 1, "w1"));
    s.hub->signInUrl("a1", 1, secret(kUrl));
    CHECK(s.act(sync::ActionKind::SignInOpened, 1, "w1"));
    CHECK(s.act(sync::ActionKind::SignInCallback, 1, "w1", kCallback));
    CHECK(s.hub->signIns().stateOf(1) == sync::SignInState::CallbackForwarded);
    // The callback forwarded, the process is exchanging the code for the login: at its deadline it gets the exchange's
    // grace (kSignInExchangeGraceMs) before it is told to end; past that, it expires.
    s.now += sync::kSignInDeadlineMs;
    CHECK(s.hub->signInDeadline() == s.now + sync::kSignInExchangeGraceMs);
    s.hub->expireSignIns();
    CHECK(s.hub->signIns().stateOf(1) == sync::SignInState::CallbackForwarded && s.runner.stopped.empty());
    s.now += sync::kSignInExchangeGraceMs - 1;
    s.hub->expireSignIns();
    CHECK(s.hub->signIns().stateOf(1) == sync::SignInState::CallbackForwarded && s.runner.stopped.empty());
    s.now += 1;
    s.hub->expireSignIns();
    CHECK(s.hub->signIns().stateOf(1) == sync::SignInState::Expired &&
          s.runner.stopped == std::vector<std::string>{"a1"});
    CHECK(s.hub->state().offers().size() == 1 && s.hub->state().offers()[0].id == 2);
    // An API key, late: dropped; the fresh flow stays.
    s.hub->signInPrinted("a1", secret(kApiKey));
    CHECK(k.files.empty() && s.hub->state().offers().size() == 1 && s.hub->signedIn().count("a1") == 0);
    // The login, late: stored, signed in, flow 2 dropped, nothing offered, nothing asked.
    s.hub->signInPrinted("a1", secret(kToken));
    CHECK(k.files["a1/oauth-token"] == kToken && s.hub->signedIn().count("a1") == 1);
    CHECK(s.hub->signIns().stateOf(2) == sync::SignInState::Dropped && s.hub->state().offers().empty());
    CHECK(s.hub->state().requests().empty() && s.store.applied(sync::kSignInIdsClient) == 2);
    std::string said;
    CHECK(s.hub->requestSignIn("a1", &said) && said == "signed in");
    CHECK(s.responder.logins == std::vector<std::string>{"a1"});
    // Late with the disk failing: held, nothing offered, and written by the retry.
    s.hub->reportSignedIn("a1", false);
    CHECK(s.act(sync::ActionKind::SignInClaim, 3, "w1"));
    s.now += sync::kSignInDeadlineMs;
    s.hub->expireSignIns();
    CHECK(s.hub->signIns().stateOf(3) == sync::SignInState::Expired && s.hub->state().offers().size() == 1);
    k.files.clear();
    k.fail = true;
    s.hub->signInPrinted("a1", secret(kToken));
    CHECK(k.files.empty() && s.hub->secrets().holding().size() == 1 && s.hub->state().offers().empty());
    k.fail = false;
    s.now += sync::kSecretRetryFirstMs;
    s.hub->retrySecrets();
    CHECK(k.files["a1/oauth-token"] == kToken && s.hub->signedIn().count("a1") == 1);
    for (const std::string& l : s.events.lines) {
        CHECK(!leaks(l));
    }
    CHECK(!leaks(s.transcript(1)));
}

std::size_t occurrences(const std::string& text, const std::string& part) {
    std::size_t n = 0;
    for (std::size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + part.size())) {
        ++n;
    }
    return n;
}

// Abandoned sign-ins write nothing into a conversation (Hub::noteAccount; AGENTS.md "The server writes nothing of its
// own into a conversation"): each failure's "ended without a login" and the fresh flow's "needs signing in" go to the
// server log, and the sign-in card asks again by itself. Red with noteAccount writing into the session again.
void hub_notice_once() {
    store::MemFs fs;
    Keeper k;
    Server s(fs, k);
    const std::string ended = "a1's sign-in ended without a login";
    const std::string needs = sync::signInNeededNotice("a1");
    const auto fail = [&](std::uint64_t id) {
        CHECK(s.hub->state().offers().size() == 1 && s.hub->state().offers()[0].id == id);
        CHECK(s.act(sync::ActionKind::SignInClaim, id, "w1"));
        s.hub->signInUrl("a1", id, secret(kUrl));
        s.hub->signInPrinted("a1", secret(kApiKey));
        CHECK(s.hub->signIns().stateOf(id) == sync::SignInState::Failed);
    };
    const auto logged = [&](const std::string& part) {
        std::size_t n = 0;
        for (const auto& l : s.events.lines) n += occurrences(l, part);
        return n;
    };
    CHECK(occurrences(s.transcript(1), needs) == 0 && logged(needs) == 1);
    const std::size_t entries = s.store.find(1)->transcript.size();
    fail(1);
    fail(2);
    CHECK(occurrences(s.transcript(1), ended) == 0 && occurrences(s.transcript(1), needs) == 0);
    CHECK(s.store.find(1)->transcript.size() == entries);
    CHECK(logged(ended) == 2 && logged(needs) == 3);
}

// The window's account rows: each account by its email. A Claude account with no email in accounts.json shows this
// machine's own Claude login's (Hub::ownClaudeEmail, read from Claude Code's config) when it is the only Claude account
// without one: a machine with one account shows one row, its email. Display only: accounts.json is not changed.
void hub_own_email() {
    store::MemFs fs;
    server::DurableStore store;
    std::string why;
    CHECK(store.open(fs, "store", &why));
    Responder responder;
    sync::Hub hub(store, sync::Limits{}, &responder);
    sync::Action ensure;
    ensure.kind = sync::ActionKind::Ensure;
    ensure.aiName = "f";
    hub.apply(ensure, &why);
    const auto rows = [&] {
        for (const sync::ServerAI& ai : hub.state().ais())
            if (ai.name == "f") return ai.accounts;
        return std::vector<sync::AccountChoice>{};
    };
    accounts::Registry one;
    one.accounts = {accounts::Account{"main", "claude"}};
    one.ais = {accounts::AI{"f", {"main"}, "main"}};
    CHECK(hub.useAccounts(one, nullptr).empty());
    CHECK(rows().size() == 1 && rows()[0].name == "main" && rows()[0].email.empty());
    hub.ownClaudeEmail("user@example.com");
    CHECK(rows().size() == 1 && rows()[0].name == "main" && rows()[0].email == "user@example.com");
    CHECK(hub.accounts()->account("main")->email.empty() && !hub.accounts()->account("main")->requiresVerifiedEmail());
    // The session on it shows the same (its primary choice).
    for (const sync::SessionId id : store.ids()) {
        const auto* s = hub.state().find(id);
        CHECK(s != nullptr && (!s->info.primaryAccount || s->info.primaryAccount->email == "user@example.com"));
    }
    // An email of its own is shown as it is.
    accounts::Registry own = one;
    own.accounts[0].email = "set@example.com";
    CHECK(hub.useAccounts(own, nullptr).empty());
    CHECK(rows().size() == 1 && rows()[0].email == "set@example.com");
    // Two Claude accounts without an email: whose login it is cannot be told, and neither shows it.
    accounts::Registry two;
    two.accounts = {accounts::Account{"main", "claude"}, accounts::Account{"spare", "claude"}};
    two.ais = {accounts::AI{"f", {"main", "spare"}, "main"}};
    CHECK(hub.useAccounts(two, nullptr).empty());
    CHECK(rows().size() == 2 && rows()[0].email.empty() && rows()[1].email.empty());
    // One with that email already: it is that one's, and the other shows none.
    two.accounts[1].email = "USER@example.com";
    CHECK(hub.useAccounts(two, nullptr).empty());
    CHECK(rows().size() == 2 && rows()[0].email.empty() && rows()[1].email == "USER@example.com");
    // Another email beside it: the one without shows this machine's.
    two.accounts[1].email = "other@example.com";
    CHECK(hub.useAccounts(two, nullptr).empty());
    CHECK(rows()[0].email == "user@example.com" && rows()[1].email == "other@example.com");
    // Never another provider's account.
    accounts::Registry other;
    other.accounts = {accounts::Account{"main", "codex"}};
    other.ais = {accounts::AI{"f", {"main"}, "main"}};
    CHECK(hub.useAccounts(other, nullptr).empty());
    CHECK(rows().size() == 1 && rows()[0].email.empty());
    // No login on this machine: nothing to show.
    CHECK(hub.useAccounts(one, nullptr).empty());
    hub.ownClaudeEmail("");
    CHECK(rows().size() == 1 && rows()[0].email.empty());
}

// An older window (format 4, from before sign-ins) and a newer server: with only such windows linked, an account is
// asked for by a paste, as before sign-ins (AGENTS.md, models/SignIn.tla FallBack). Since 2026-12-01 the server refuses
// such a window at its Hello (kMinPeer 6), so no link of it ever reaches the hook; the hook is driven directly here.
void hub_older() {
    // Which windows act on a sign-in is the link's format, the older of the two Hellos' protos, and nothing else
    // (sync::takesSignIn): a window of format 4 (from before sign-ins) with this server does not, one of 5 does.
    const std::uint32_t older = sync::linkFormat(4, sync::kStateFormat);
    const std::uint32_t current = sync::linkFormat(sync::kStateFormat, sync::kStateFormat);
    CHECK(!sync::takesSignIn(older) && sync::takesSignIn(current));
    CHECK(!sync::takesSignIn(sync::linkFormat(sync::kStateFormat, 4)));   // an older server's link
    // Only older windows linked from the start: a1 is asked for by a paste, no flow is minted.
    {
        store::MemFs fs;
        Keeper k;
        std::uint32_t linked = older;
        Server s(fs, k, [&linked] { return sync::takesSignIn(linked); });
        CHECK(s.hub->state().offers().empty() && s.store.applied(sync::kSignInIdsClient) == 0);
        const std::vector<sync::SecretRequest> r = s.hub->state().requests();
        CHECK(r.size() == 1 && r[0].account == "a1" && r[0].what == "oauth-token" && holds(r[0].why, "too old"));
        std::string said;
        CHECK(s.hub->requestSignIn("a1", &said) && holds(said, "asked for by a paste"));
        CHECK(s.hub->state().requests().size() == 1 && s.store.applied(sync::kSignInIdsClient) == 0);
        // A newer window links: the paste stays asked for (it shows the dialog too); nothing more is minted.
        linked = current;
        s.hub->signInWindowsChanged();
        CHECK(s.hub->state().requests().size() == 1 && s.hub->state().offers().empty());
        // The person pastes: stored, as any paste is.
        CHECK(s.act(sync::ActionKind::SecretAnswer, r[0].id, "", kToken));
        CHECK(k.files["a1/oauth-token"] == kToken && s.hub->state().requests().empty());
    }
    // A newer window, then only older ones: the needed flow ends and a paste is asked for; a flow a window holds goes
    // on; a lost login while only older ones are linked is asked for by a paste.
    {
        store::MemFs fs;
        Keeper k;
        std::uint32_t linked = current;
        Server s(fs, k, [&linked] { return sync::takesSignIn(linked); });
        CHECK(s.hub->state().offers().size() == 1 && s.hub->state().requests().empty());
        s.hub->reportSignedIn("a2", false);
        CHECK(s.hub->state().offers().size() == 2);
        CHECK(s.act(sync::ActionKind::SignInClaim, 2, "w1"));
        CHECK(s.hub->signIns().stateOf(2) == sync::SignInState::Started);
        s.hub->signInWindowsChanged();      // a newer window still there: nothing changes
        CHECK(s.hub->signIns().stateOf(1) == sync::SignInState::Needed);
        linked = older;
        s.hub->signInWindowsChanged();
        CHECK(s.hub->signIns().stateOf(1) == sync::SignInState::Dropped);
        CHECK(s.hub->signIns().stateOf(2) == sync::SignInState::Started);
        const std::vector<sync::SecretRequest> r = s.hub->state().requests();
        CHECK(r.size() == 1 && r[0].account == "a1");
        CHECK(s.hub->state().offers().size() == 1 && s.hub->state().offers()[0].id == 2);
        bool logged = false;
        for (const std::string& l : s.events.lines) {
            logged = logged || holds(l, "sign-in 1: a1: no window here signs in in the browser");
            CHECK(!leaks(l));
        }
        CHECK(logged);
        CHECK(s.store.applied(sync::kSignInIdsClient) == 2);
    }
    // A running flow whose window went away, then only older windows: no window left can take it over, so it ends at
    // once, its process told to end, and the paste is asked for (models/SignIn.tla FallBack). The process prints its
    // login late all the same: stored, the account signed in, and the paste asked for is answered and closed, so
    // nobody is asked to paste a login that is there (NoAskWhenSignedIn).
    {
        store::MemFs fs;
        Keeper k;
        std::uint32_t linked = current;
        Server s(fs, k, [&linked] { return sync::takesSignIn(linked); });
        CHECK(s.act(sync::ActionKind::SignInClaim, 1, "w1"));
        s.hub->signInUrl("a1", 1, secret(kUrl));
        CHECK(s.act(sync::ActionKind::SignInOpened, 1, "w1"));
        s.hub->signInWindowGone("w1");
        CHECK(s.hub->signIns().stateOf(1) == sync::SignInState::Waiting && s.runner.stopped.empty());
        CHECK(s.hub->state().offers().size() == 1 && s.hub->state().offers()[0].opener.empty());
        linked = older;
        s.hub->signInWindowsChanged();
        CHECK(s.hub->signIns().stateOf(1) == sync::SignInState::Dropped);
        CHECK(s.runner.stopped == std::vector<std::string>{"a1"});
        const std::vector<sync::SecretRequest> r = s.hub->state().requests();
        CHECK(r.size() == 1 && r[0].account == "a1" && r[0].what == "oauth-token");
        s.hub->signInPrinted("a1", secret(kToken));
        CHECK(k.files["a1/oauth-token"] == kToken && s.hub->signedIn().count("a1") == 1);
        CHECK(s.hub->state().requests().empty() && s.hub->secrets().open().empty());
        CHECK(s.hub->secrets().stateOf(r[0].id) == sync::SecretState::Stored);
        // The window's answer to the closed paste, crossing it, is late: nothing more is written.
        const std::size_t writes = k.files.size();
        s.act(sync::ActionKind::SecretAnswer, r[0].id, "", kToken);
        CHECK(k.files.size() == writes && s.hub->secrets().open().empty());
        for (const std::string& l : s.events.lines) {
            CHECK(!leaks(l));
        }
    }
    // The same, a flow a window still holds: it goes on, and no paste is asked for.
    {
        store::MemFs fs;
        Keeper k;
        std::uint32_t linked = current;
        Server s(fs, k, [&linked] { return sync::takesSignIn(linked); });
        CHECK(s.act(sync::ActionKind::SignInClaim, 1, "w1"));
        linked = older;
        s.hub->signInWindowsChanged();
        CHECK(s.hub->signIns().stateOf(1) == sync::SignInState::Started && s.runner.stopped.empty());
        CHECK(s.hub->state().requests().empty());
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// The leak test: one whole sign-in with stray callbacks, an API key, a held login and a restart, and every output
// searched: the log lines, every session's transcript, the store's files, every state sent (the other window's whole,
// the claiming window's but for its own URL), and the actions' wire.

void leak() {
    store::MemFs fs;
    Keeper k;
    std::vector<std::string> outputs;
    {
        Server s(fs, k);
        s.act(sync::ActionKind::SignInClaim, 1, "w1");
        s.hub->signInUrl("a1", 1, secret(kUrl));
        outputs.push_back(s.hub->stateFor("w2").init_diff());
        outputs.push_back(sync::stateFile(s.hub->stateFor("w1")));
        s.act(sync::ActionKind::SignInOpened, 1, "w1");
        s.act(sync::ActionKind::SignInCallback, 1, "w2", kCallback);
        s.act(sync::ActionKind::SignInCallback, 1, "w1", "code=" + kCode + "&state=" + kOtherState);
        s.act(sync::ActionKind::SignInCallback, 1, "w1", kCallback);
        s.hub->signInPrinted("a1", secret(kApiKey));
        s.act(sync::ActionKind::SignInClaim, 2, "w1");
        s.hub->signInUrl("a1", 2, secret(kUrl));
        k.fail = true;
        s.hub->signInPrinted("a1", secret(kToken));
        outputs.push_back(s.hub->stateFor("w1").init_diff());
        outputs.push_back(s.hub->state().init_diff());
        outputs.insert(outputs.end(), s.events.lines.begin(), s.events.lines.end());
        outputs.push_back(s.transcript(1));
    }
    {
        Server s(fs, k);
        outputs.push_back(s.hub->state().init_diff());
        outputs.insert(outputs.end(), s.events.lines.begin(), s.events.lines.end());
        outputs.push_back(s.transcript(1));
    }
    std::vector<std::string> files;
    fs.list("store", files);
    CHECK(!files.empty());
    for (const std::string& f : files) {
        store::Bytes bytes;
        if (fs.read_all("store/" + f, bytes).is_ok()) {
            outputs.emplace_back(bytes.begin(), bytes.end());
        }
    }
    for (const std::string& text : outputs) {
        CHECK(!leaks(text));
    }
    CHECK(outputs.size() > 10);
}

// ---------------------------------------------------------------------------------------------------------------------
// Sign-in by a pasted code (sync/signin.h signsInByPastedCode, models/SignInPaste.tla): Antigravity's Google login,
// whose page shows a code to paste back. The window holding the flow opens the vendor's own URL wherever it runs, and
// the code pasted into that window goes to the waiting process once; every other code is refused with a plain line.

const std::string kGoogle = "https://accounts.google.com/o/oauth2/auth?access_type=offline&client_id=fake-client"
                            "&redirect_uri=https%3A%2F%2Fantigravity.google%2Foauth-callback&state=" + kState;
// A made-up code of the shape Google's page shows.
const std::string kPasted = "4/0AfakePqZ8wX3cV6bN9mA2sD5fG7hJ1kL4pO0iUyTrEwQ";

bool leaksPasted(const std::string& text) {
    static const test::LeakScan scan(kPasted);
    return scan.in(text) || leaks(text);
}

void paste_urls() {
    sync::SignInTarget t;
    CHECK(sync::signsInByPastedCode("antigravity") && !sync::signsInByPastedCode("claude") &&
          !sync::signsInByPastedCode("codex"));
    CHECK(sync::enrollsByHelper("antigravity") && sync::hasSignIn("antigravity") &&
          !sync::usesLocalSignInPage("antigravity") && sync::usesLocalSignInPage("codex"));
    // The vendor's own page, any path, no gate; nothing else of Google's or anyone's.
    CHECK(sync::parseSignInUrl("antigravity", kGoogle, &t) && t == sync::SignInTarget{});
    for (const std::string& bad : {std::string("http://accounts.google.com/o/oauth2/auth"),
                                   std::string("https://accounts.google.com.evil.example/o/oauth2/auth"),
                                   std::string("https://evil.example@accounts.google.com/o/oauth2/auth"),
                                   std::string("https://accounts.google.com:443/o/oauth2/auth"),
                                   std::string("https://accounts.google.com"),
                                   std::string("https://accounts.google.com?x=1"),
                                   std::string("https://accounts.google.com/a b"),
                                   std::string("http://127.0.0.1:5000/nexus-signin/") + std::string(64, 'a'),
                                   "https://accounts.google.com/" + std::string(sync::kSignInUrlBytes, 'a')}) {
        CHECK(!sync::parseSignInUrl("antigravity", bad, &t));
    }
    // A claude URL is not an Antigravity one, nor the reverse.
    CHECK(!sync::parseSignInUrl("antigravity", kUrl, &t) && !sync::parseSignInUrl("claude", kGoogle, &t));
    // The code's shape: one token of printable ASCII, at most kSignInCodeBytes.
    CHECK(sync::isSignInCode(secret(kPasted)) && sync::isSignInCode(secret(std::string(sync::kSignInCodeBytes, 'a'))));
    for (const std::string& bad : {std::string(), std::string("a b"), std::string("a\nb"), std::string("\x7f"),
                                   std::string(sync::kSignInCodeBytes + 1, 'a'), std::string("caf\xc3\xa9")}) {
        CHECK(!sync::isSignInCode(secret(bad)));
    }
}

// A running server, first without a desktop, then with the login window connected but still hidden.
// Drive the real hub, window snapshot and command poll. The model reads the same observations as the unit test.
void windowLater(const std::string& provider, std::string* trace = nullptr, bool early = false) {
    using Poll = server::SignInWait::Poll;
    store::MemFs fs;
    Keeper k;
    bool linked = false;
    auto connected = [&] { return linked; };
    Server s(fs, k, connected, false, connected, provider);
    CHECK(s.hub->state().offers().empty());
    s.hub->reportSignedIn("a1", false);
    CHECK(std::count(s.events.lines.begin(), s.events.lines.end(), "account a1: " + std::string(sync::kSignInWaiting)) == 1);
    server::SignInWait wait;
    constexpr auto budget = sync::kSignInDeadlineMs + 60000;
    const auto requested = s.now;
    auto step = [&](const char* op, Poll expected) {
        std::string said;
        CHECK(s.hub->requestSignIn("a1", &said) && !leaks(said));
        const Poll poll = wait.poll(said, s.now, budget);
        CHECK(poll == expected);
        CHECK(s.store.applied(sync::kSignInIdsClient) == 1);
        CHECK(s.hub->state().requests().empty());
        const auto snapshot = s.hub->stateFor("w1", "c1");
        CHECK(snapshot.offers().size() == 1 && snapshot.offers().front().id == 1);
        CHECK(snapshot.sessions().size() == 1 && snapshot.sessions().front()->id == 1);
        if (trace) {
            // Reversed witness: the old command counted from invocation, even before login.
            const bool timeout = early ? s.now - requested >= budget : poll == Poll::TimedOut;
            if (!trace->empty()) *trace += ",\n";
            *trace += std::string("[op |-> \"") + op + "\", announced |-> " +
                (poll == Poll::WaitingForWindow ? "TRUE" : "FALSE") + ", expired |-> " +
                (timeout ? "TRUE" : "FALSE") + ", starts |-> " + std::to_string(s.runner.started.size()) + "]";
        }
    };
    step("ask", Poll::WaitingForWindow);
    s.now += 2 * budget;
    s.hub->expireSignIns();
    step("later", Poll::Pending);
    CHECK(!s.hub->signInDeadline() && s.runner.started.empty());
    linked = true;
    s.hub->signInWindowsChanged();
    step("attach", Poll::Pending);
    CHECK(!s.hub->signInDeadline() && s.runner.started.empty());
    sync::Action claim;
    claim.kind = sync::ActionKind::SignInClaim;
    claim.num = ++s.num;
    claim.request = 1;
    claim.text = "w1";
    claim.pastesCode = true;
    std::string why;
    CHECK(s.hub->apply(claim, &why, "c1"));
    step("claim", Poll::Pending);
    CHECK(s.runner.started.size() == 1 && s.hub->signInDeadline() == s.now + sync::kSignInDeadlineMs);
    if (sync::signsInByPastedCode(provider)) {
        s.hub->signInUrl("a1", 1, secret(kGoogle));
        s.hub->signInCodeWanted("a1", 1);
        CHECK(s.hub->stateFor("w1", "c1").offers().front().codeWanted);
        CHECK(!s.hub->stateFor("w2", "c2").offers().front().codeWanted);
    }
    linked = false;
    s.hub->signInWindowGone("w1");
    s.hub->signInWindowsChanged();
    s.now += budget - 1;
    step("gone", Poll::Pending);
    ++s.now;
    step("limit", Poll::TimedOut);
    CHECK(s.runner.started.size() == 1);
}

void paste_desk() {
    sync::SignInDesk d;
    std::string why;
    sync::SignInEffects e = d.need(1, "g1", "antigravity");
    e = d.claim(1, "w1", 0);
    CHECK(e.start.size() == 1);
    // A code before the URL, or before the process asked: refused, not consumed, in no effect.
    e = d.code(1, "w1", secret(kPasted), &why);
    CHECK(e.codes.empty() && holds(why, "not waiting for a code yet") && !e.changed);
    e = d.url("g1", 1, secret(kGoogle));
    CHECK(d.stateOf(1) == sync::SignInState::UrlSent);
    // The window holding it sees the URL, with no code wanted yet; another sees neither.
    CHECK(d.offersFor("w1")[0].url.bytes() == kGoogle && !d.offersFor("w1")[0].codeWanted);
    // The process asks: the holder alone is told, once.
    e = d.codeWanted("g1", 1);
    CHECK(e.changed && d.offersFor("w1")[0].codeWanted);
    CHECK(!d.offersFor("w2")[0].codeWanted && d.offersFor("w2")[0].url.empty() &&
          d.offersFor("w2")[0].opener == sync::kSignInHeldBy && !d.offersFor("")[0].codeWanted);
    CHECK(!d.codeWanted("g1", 1).changed && !d.codeWanted("g1", 2).changed);
    // Another window's code: refused, said so; a code for no flow: refused.
    why.clear();
    e = d.code(1, "w2", secret(kPasted), &why);
    CHECK(e.codes.empty() && holds(why, "another nexus window"));
    why.clear();
    e = d.code(1, "", secret(kPasted), &why);
    CHECK(e.codes.empty() && holds(why, "another nexus window"));
    why.clear();
    e = d.code(9, "w1", secret(kPasted), &why);
    CHECK(e.codes.empty() && holds(why, "No sign-in is waiting"));
    // Not a code's shape: refused, and the flow still takes the right one.
    why.clear();
    e = d.code(1, "w1", secret("two words"), &why);
    CHECK(e.codes.empty() && holds(why, "not a sign-in code") && d.offersFor("w1")[0].codeWanted);
    // The holder's code: handed to the process, once.
    why.clear();
    e = d.code(1, "w1", secret(kPasted), &why);
    CHECK(why.empty() && e.codes.size() == 1 && e.codes[0].id == 1 && e.codes[0].account == "g1" &&
          e.codes[0].code.bytes() == kPasted && e.changed && !d.offersFor("w1")[0].codeWanted);
    for (const std::string& l : e.log) {
        CHECK(!leaksPasted(l));
    }
    // A second code, from the holder or anyone: refused.
    why.clear();
    e = d.code(1, "w1", secret(kPasted), &why);
    CHECK(e.codes.empty() && holds(why, "already sent"));
    CHECK(!d.codeWanted("g1", 1).changed);      // asked again after a code: the flow takes no second
    // The process ends; a code for an ended flow is refused.
    e = d.exited("g1", 1, "it exited 1");
    why.clear();
    e = d.code(1, "w1", secret(kPasted), &why);
    CHECK(e.codes.empty() && holds(why, "No sign-in is waiting"));
    // A claude flow never takes a code.
    sync::SignInDesk c;
    c.need(5, "a1", "claude");
    c.claim(5, "w1", 0);
    c.url("a1", 5, secret(kUrl));
    CHECK(!c.codeWanted("a1", 5).changed);
    why.clear();
    CHECK(c.code(5, "w1", secret(kPasted), &why).codes.empty() && holds(why, "No sign-in is waiting"));
    // A window whose link ends lets go: its code is refused; the window that takes the flow over may paste.
    sync::SignInDesk t;
    t.need(2, "g1", "antigravity");
    t.claim(2, "w1", 0);
    t.url("g1", 2, secret(kGoogle));
    t.codeWanted("g1", 2);
    t.windowGone("w1");
    why.clear();
    CHECK(t.code(2, "w1", secret(kPasted), &why).codes.empty() && holds(why, "another nexus window"));
    t.claim(2, "w2", 0);
    CHECK(t.offersFor("w2")[0].codeWanted);
    why.clear();
    CHECK(t.code(2, "w2", secret(kPasted), &why).codes.size() == 1 && why.empty());
}

void paste_opener() {
    // A window on another machine (same never) opens the vendor's own URL with no gate, and binds nothing.
    sync::SignInOpener w("w1");
    sync::SignInOffer g{1, "g1", "antigravity", "w1", "studio", secret(kGoogle), false};
    w.received({g});
    const std::string account = "g1";
    sync::SignInOpener::Step s = w.next(sameNever, nullptr, &account);
    CHECK(s.kind == sync::SignInOpener::Step::Kind::Open && !s.gate && s.url.bytes() == kGoogle && w.gate() == 0);
    // On the server's machine too.
    sync::SignInOpener l("w2");
    g.opener = "w2";
    l.received({g});
    s = l.next(sameAlways, nullptr, &account);
    CHECK(s.kind == sync::SignInOpener::Step::Kind::Open && !s.gate);
    // Shown with no account named, an older window claims no Antigravity flow on its own.
    sync::SignInOpener o("w3");
    g.opener.clear();
    g.url.clear();
    o.received({g});
    o.shown();
    CHECK(o.next(sameAlways, nullptr).kind == sync::SignInOpener::Step::Kind::None);
    const std::string page = "http://127.0.0.1:5000/nexus-signin/" + std::string(64, 'a');
    CHECK(sync::isLocalSignInPage(page) && !sync::isLocalSignInPage(kGoogle) &&
          !sync::isLocalSignInPage("http://127.0.0.1:5000/nexus-signin/" + std::string(63, 'a')));
}

// The runner's part (sync::CodeHandoff, what src/server/signin_runner.cpp runs on each process): the helper's messages
// parsed; the code asked for only after the URL, once, by a process that signs in by a pasted code; taken only for its
// flow, while asked, not ending, once, and only a code; written in pieces as the terminal takes them.
void paste_runner() {
    using Said = sync::CodeHandoff::Said;
    std::string_view word;
    std::string_view payload;
    CHECK(sync::parseHelperMessage("7-abc https://x\n", &word, &payload) && word == "7-abc" && payload == "https://x");
    CHECK(sync::parseHelperMessage("7-abc ?code\n", &word, &payload) && payload == "?code");
    CHECK(!sync::parseHelperMessage("7-abc https://x", &word, &payload));     // no line end
    CHECK(!sync::parseHelperMessage("7-abc\n https://x", &word, &payload));   // the space after it
    CHECK(!sync::parseHelperMessage("", &word, &payload));

    sync::CodeHandoff h;
    // Asked before its URL: dropped, and no code is taken.
    CHECK(h.heard("?code", true) == Said::None && !h.asked() && !h.take(3, 3, false, secret(kPasted)));
    CHECK(h.heard(kGoogle, true) == Said::Url && h.urlSent() && h.heard("https://other", true) == Said::None);
    // A code before it is asked for: dropped.
    CHECK(!h.take(3, 3, false, secret(kPasted)) && !h.pending() && !h.taken());
    CHECK(h.heard("?code", true) == Said::CodeWanted && h.asked() && h.heard("?code", true) == Said::None);
    // The wrong flow, a process ending, a paste that is no code: dropped, and the one code is still to come.
    CHECK(!h.take(4, 3, false, secret(kPasted)) && !h.take(3, 3, true, secret(kPasted)));
    CHECK(!h.take(3, 3, false, secret("two words")) && !h.take(3, 3, false, secret("")) && !h.taken());
    CHECK(h.take(3, 3, false, secret(kPasted)) && h.taken() && h.pending());
    // A second code: dropped.
    CHECK(!h.take(3, 3, false, secret("4/0another")));
    // Written in pieces: 5 bytes, then the terminal is full (the rest waits for a later serve), then interrupted, then
    // the rest; the line the terminal got is the code and its line end, once.
    std::string wrote;
    int calls = 0;
    const auto writer = [&](const char* b, std::size_t n) -> long {
        ++calls;
        if (calls == 1) {
            wrote.append(b, 5);
            return 5;
        }
        if (calls == 2) {
            errno = EAGAIN;
            return -1;
        }
        if (calls == 3) {
            errno = EINTR;
            return -1;
        }
        wrote.append(b, n);
        return static_cast<long>(n);
    };
    h.drain(writer);
    CHECK(calls == 2 && wrote == kPasted.substr(0, 5) && h.pending());
    h.drain(writer);
    CHECK(calls == 4 && wrote == kPasted + "\n" && !h.pending());
    // The terminal gone mid-line: the rest is dropped, and nothing is left to write.
    sync::CodeHandoff gone;
    CHECK(gone.heard(kGoogle, true) == Said::Url && gone.heard("?code", true) == Said::CodeWanted);
    CHECK(gone.take(1, 1, false, secret(kPasted)));
    std::string part;
    gone.drain([&](const char* b, std::size_t) -> long {
        if (part.empty()) {
            part.append(b, 3);
            return 3;
        }
        errno = EIO;
        return -1;
    });
    CHECK(part == kPasted.substr(0, 3) && !gone.pending());
    // A process that does not sign in by a pasted code (`claude setup-token`, codex) is never asked.
    sync::CodeHandoff other;
    CHECK(other.heard(kGoogle, false) == Said::Url && other.heard("?code", false) == Said::None);
    // A URL from the terminal counts: a helper's after it is dropped.
    sync::CodeHandoff terminal;
    CHECK(terminal.takeUrl() && !terminal.takeUrl() && terminal.heard(kGoogle, false) == Said::None);
}

// The server's naming of a window's sign-in actions by its link (sync::Hub::fromLink, src/server/server.cpp): whatever
// token an opened, a callback or a code carries, it is the link's; a claim by a fresh valid token renames the link.
void paste_link() {
    using sync::Hub;
    for (sync::ActionKind kind : {sync::ActionKind::SignInCode, sync::ActionKind::SignInOpened,
                                  sync::ActionKind::SignInCallback}) {
        sync::Action a;
        a.kind = kind;
        a.text = "w2";
        a.request = 3;
        a.session = 2;
        a.secret = secret(kPasted);
        const Hub::LinkAction r = Hub::fromLink(a, "w1");
        CHECK(r.action.text == "w1" && !r.renamed && r.token == "w1" && r.action.secret.bytes() == kPasted &&
              r.action.request == 3 && r.action.session == 2);
        // Before the link claimed anything: named by no token, which the desk refuses.
        CHECK(Hub::fromLink(a, "").action.text.empty());
        a.text = "w1";
        CHECK(Hub::fromLink(a, "w1").action == a);
    }
    sync::Action claim;
    claim.kind = sync::ActionKind::SignInClaim;
    claim.text = "w2";
    const Hub::LinkAction r = Hub::fromLink(claim, "w1");
    CHECK(r.renamed && r.token == "w2" && r.action == claim);
    claim.text = "not a token!";
    CHECK(!Hub::fromLink(claim, "w1").renamed && Hub::fromLink(claim, "w1").token == "w1");
    claim.text = "w1";
    CHECK(!Hub::fromLink(claim, "w1").renamed);
    sync::Action send;
    send.kind = sync::ActionKind::Send;
    send.text = "w9";
    CHECK(Hub::fromLink(send, "w1").action == send && !Hub::fromLink(send, "w1").renamed);
}

void paste_codecs() {
    sync::Action code;
    code.kind = sync::ActionKind::SignInCode;
    code.request = 4;
    code.text = "w1";
    code.session = 9;
    code.secret = secret(kPasted);
    sync::Actions up;
    up.add(code);
    const std::vector<sync::Action> got = sync::Actions::parse(up.init_diff());
    CHECK(got.size() == 1 && got[0].kind == sync::ActionKind::SignInCode && got[0].request == 4 &&
          got[0].text == "w1" && got[0].session == 9 && got[0].secret.bytes() == kPasted);
    CHECK(holds(sync::describe(got[0]), "sign-in 4") && !leaksPasted(sync::describe(got[0])));
    // A claim's pastes_code rides up, and a claim without it reads false.
    sync::Action claim;
    claim.kind = sync::ActionKind::SignInClaim;
    claim.request = 4;
    claim.text = "w1";
    claim.pastesCode = true;
    sync::Actions claims;
    claims.add(claim);
    claim.pastesCode = false;
    claims.add(claim);
    const std::vector<sync::Action> read = sync::Actions::parse(claims.init_diff());
    CHECK(read.size() == 2 && read[0].pastesCode && !read[1].pastesCode);
    // The offer's code_wanted rides down, for the holder.
    sync::Sessions s;
    s.setOffers({sync::SignInOffer{3, "g1", "antigravity", "w1", "studio", secret(kGoogle), true}});
    sync::Sessions back;
    back.apply_string(s.init_diff());
    CHECK(back == s && back.offers()[0].codeWanted);
}

void paste_hub() {
    store::MemFs fs;
    Keeper keeper;
    Server s(fs, keeper);
    auto registry = *s.hub->accounts();
    accounts::Account g{"g1", "antigravity"};
    g.signInOnUse = true;
    registry.accounts.push_back(g);
    registry.ais.push_back(accounts::AI{"agy", {g.name}, g.name});
    s.hub->useAccounts(registry, nullptr);
    sync::Action ensure;
    ensure.kind = sync::ActionKind::Ensure;
    ensure.aiName = "agy";
    std::string why;
    CHECK(s.hub->apply(ensure, &why));
    // A window from before sign-in by a pasted code (its claim without pastes_code) is refused the flow with a plain
    // line in its tab: nothing starts, and the flow stays for a window that can take the code.
    sync::Action old;
    old.num = ++s.num;
    old.kind = sync::ActionKind::SignInClaim;
    old.text = "w0";
    old.session = 2;
    old.account = g.name;
    CHECK(!s.hub->apply(old, &why, "c1") && holds(why, "cannot take") && s.runner.started.empty());
    CHECK(holds(s.transcript(2), "Update this nexus window") && s.store.applied("c1") == s.num);
    CHECK(s.hub->signIns().flowOf(g.name) && s.hub->signIns().flowOf(g.name)->second == sync::SignInState::Needed);
    sync::Action claim;
    claim.num = ++s.num;
    claim.kind = sync::ActionKind::SignInClaim;
    claim.text = "w1";
    claim.session = 2;
    claim.account = g.name;
    claim.pastesCode = true;
    CHECK(s.hub->apply(claim, &why, "c1") && s.runner.started.size() == 1);
    const auto flow = s.hub->signIns().flowOf(g.name);
    CHECK(flow.has_value());
    if (!flow) return;
    const std::uint64_t id = flow->first;
    s.hub->signInUrl(g.name, id, secret(kGoogle));
    s.hub->signInCodeWanted(g.name, id);
    // The fixture's other accounts have flows too: read g1's.
    auto offerOf = [&](const sync::Sessions& state) {
        for (const sync::SignInOffer& o : state.offers()) {
            if (o.account == g.name) {
                return o;
            }
        }
        return sync::SignInOffer{};
    };
    CHECK(offerOf(s.hub->stateFor("w1")).codeWanted && offerOf(s.hub->stateFor("w1")).url.bytes() == kGoogle);
    CHECK(!offerOf(s.hub->stateFor("w2")).codeWanted && !offerOf(s.hub->state()).codeWanted);
    CHECK(offerOf(s.hub->stateFor("w2")).url.empty() && offerOf(s.hub->stateFor("w2")).opener == sync::kSignInHeldBy);
    auto paste = [&](const std::string& token, std::uint64_t request, const std::string& value,
                     sync::SessionId session = 2) {
        sync::Action a;
        a.num = ++s.num;
        a.kind = sync::ActionKind::SignInCode;
        a.request = request;
        a.text = token;
        a.session = session;
        a.account = g.name;
        a.secret = secret(value);
        why.clear();
        return s.hub->apply(a, &why, "c1");
    };
    // From another window: refused, a plain line in the tab, nothing handed over; counted all the same.
    CHECK(!paste("w2", id, kPasted) && holds(why, "another nexus window") && s.runner.codes.empty());
    CHECK(holds(s.transcript(2), "another nexus window") && s.store.applied("c1") == s.num);
    // A refusal naming a session not on the code's account (session 1), or none the server holds: no notice there,
    // a log line instead.
    CHECK(s.store.find(1) != nullptr && s.store.find(1)->info.account != g.name);
    const std::string one = s.transcript(1);
    const std::size_t logged = s.events.lines.size();
    CHECK(!paste("w2", id, kPasted, 1) && holds(why, "another nexus window") && s.transcript(1) == one);
    CHECK(!paste("w2", id, kPasted, 99) && s.runner.codes.empty());
    CHECK(std::count_if(s.events.lines.begin() + static_cast<std::ptrdiff_t>(logged), s.events.lines.end(),
                        [](const std::string& l) { return holds(l, "no notice written"); }) == 2);
    // For no flow: refused.
    CHECK(!paste("w1", id + 5, kPasted) && holds(why, "No sign-in is waiting") && s.runner.codes.empty());
    // From the holder: handed to the waiting process, once.
    CHECK(paste("w1", id, kPasted) && s.runner.codes == std::vector<std::string>{std::to_string(id) + " g1 " + kPasted});
    // A second: refused.
    CHECK(!paste("w1", id, kPasted) && holds(why, "already sent") && s.runner.codes.size() == 1);
    // The process enrolls: the account is signed in.
    s.hub->probeSignInWith([&](const accounts::Account& a) { return a.name == g.name; });
    s.hub->signInEnrolled(g.name, g.provider, id);
    CHECK(s.hub->signedIn().count(g.name) == 1 && !s.hub->signIns().live(g.name));
    // The code is in no transcript, no log line and no state.
    for (sync::SessionId sid : s.store.ids()) {
        CHECK(!leaksPasted(s.transcript(sid)));
    }
    for (const std::string& l : s.events.lines) {
        CHECK(!leaksPasted(l));
    }
    CHECK(!leaksPasted(sync::stateFile(s.hub->stateFor("w1"))) && !leaksPasted(s.hub->stateFor("w1").init_diff()));
}

// Claude's sign-in from a window on another machine (sync/signin.h claudePastePage, SignInDesk::pastePage,
// SignInOpener::opensPastePage; models/SignInPaste.tla with Listens): `claude auth login` prints, beside the URL whose
// redirect goes to its listener, a page for a browser that cannot reach it, whose code the person pastes back.
const std::string kClaudePaste = "https://claude.ai/oauth/authorize?z-fakePgQm8vTrXw4kGdHbN2pL7cJ9sZ1aE6";

void claude_paste_urls() {
    sync::SignInTarget t;
    // The short form the program prints, and the long form naming Claude's own code page; on claude.com too.
    CHECK(sync::claudePastePage(kClaudePaste));
    CHECK(sync::claudePastePage("https://claude.ai/oauth/authorize?code=true&client_id=fake&redirect_uri="
                                "https%3A%2F%2Fplatform.claude.com%2Foauth%2Fcode%2Fcallback&state=" + kState));
    CHECK(sync::claudePastePage("https://claude.com/cai/oauth/authorize?z-fake"));
    // The listener's URL is not one (its redirect goes to the server's loopback), nor any other host, path or shape.
    for (const std::string& bad : {kUrl, std::string("http://claude.ai/oauth/authorize?z-fake"),
                                   std::string("https://claude.ai.evil.example/oauth/authorize?z-fake"),
                                   std::string("https://evil.example@claude.ai/oauth/authorize?z-fake"),
                                   std::string("https://claude.ai:443/oauth/authorize?z-fake"),
                                   std::string("https://claude.ai/login?z-fake"),
                                   std::string("https://claude.ai/cai/oauth/authorize?z-fake"),
                                   std::string("https://claude.ai/oauth/authorize"),
                                   std::string("https://claude.ai/oauth/authorize?"),
                                   std::string("https://claude.ai/oauth/authorize?z-a b"),
                                   std::string("https://claude.ai/oauth/authorize?z-a\\b"),
                                   std::string("https://claude.ai/oauth/authorize?z-a#frag"),
                                   std::string("https://claude.ai/oauth/authorize?redirect_uri=https%3A%2F%2Fevil.example%2Fx"),
                                   kGoogle,
                                   "https://claude.ai/oauth/authorize?z-" + std::string(sync::kSignInUrlBytes, 'a')}) {
        CHECK(!sync::claudePastePage(bad));
    }
    // A window takes it as a claude flow's page to open, with no gate; never as another provider's.
    CHECK(sync::parseOfferedSignInUrl("claude", kClaudePaste, &t) && t == sync::SignInTarget{});
    CHECK(!sync::parseOfferedSignInUrl("antigravity", kClaudePaste, &t) && !sync::parseSignInUrl("claude", kClaudePaste, &t));
    // The terminal's own bytes (`claude auth login` 2.1, a made-up challenge): the page in an OSC 8 hyperlink and in
    // colour, before its prompt. The paste scanner takes it; the listener's scanner does not.
    const std::string E = "\x1b";
    const std::string screen = "Opening browser to sign in\xe2\x80\xa6\r\nIf the browser didn't open, visit:\r\n" + E +
                               "]8;;" + kClaudePaste + "\x07" + E + "[94m" + kClaudePaste + E + "[39m" + E + "]8;;\x07\r\n"
                               "Paste code here if prompted > ";
    for (std::size_t cut = 0; cut <= screen.size(); ++cut) {
        sync::UrlScanner paste("claude", sync::claudePastePage);
        sync::UrlScanner listener("claude");
        paste.feed(screen.substr(0, cut));
        paste.feed(screen.substr(cut));
        listener.feed(screen);
        CHECK(paste.found() && paste.take().bytes() == kClaudePaste && !listener.found());
    }
}

void claude_paste_desk() {
    sync::SignInDesk d;
    std::string why;
    d.need(1, "a1", "claude");
    d.claim(1, "w1", 0);
    // A page before the URL: late, the flow as it was.
    sync::SignInEffects e = d.pastePage("a1", 1, secret(kClaudePaste));
    CHECK(!e.changed && d.offersFor("w1")[0].pasteUrl.empty());
    d.url("a1", 1, secret(kUrl));
    // Not Claude's page, the wrong id, another account: dropped, nothing asked.
    CHECK(!d.pastePage("a1", 1, secret(kUrl)).changed && !d.pastePage("a1", 2, secret(kClaudePaste)).changed &&
          !d.pastePage("a9", 1, secret(kClaudePaste)).changed && !d.offersFor("w1")[0].codeWanted);
    e = d.pastePage("a1", 1, secret(kClaudePaste));
    CHECK(e.changed);
    for (const std::string& l : e.log) {
        CHECK(!holds(l, "fakePg") && !holds(l, "claude.ai"));
    }
    // The holder alone sees the page and is asked for the code; once.
    CHECK(d.offersFor("w1")[0].pasteUrl.bytes() == kClaudePaste && d.offersFor("w1")[0].codeWanted &&
          d.offersFor("w1")[0].url.bytes() == kUrl);
    CHECK(d.offersFor("w2")[0].pasteUrl.empty() && !d.offersFor("w2")[0].codeWanted && d.offers()[0].pasteUrl.bytes() == kClaudePaste);
    CHECK(!d.pastePage("a1", 1, secret(kClaudePaste)).changed);
    // Another window's code: refused. The holder's: to the process, once.
    CHECK(d.code(1, "w2", secret(kPasted), &why).codes.empty() && holds(why, "another nexus window"));
    why.clear();
    e = d.code(1, "w1", secret(kPasted), &why);
    CHECK(why.empty() && e.codes.size() == 1 && e.codes[0].code.bytes() == kPasted && !d.offersFor("w1")[0].codeWanted);
    // The code went: a redirect for it (the holder opened the page, and its browser came back too) is never replayed.
    d.opened(1, "w1");
    CHECK(d.callback(1, "w1", secret(kCallback)).replays.empty());
    // The other way round: the redirect replayed, then no code is taken, and none is asked for.
    sync::SignInDesk r;
    r.need(2, "a1", "claude");
    r.claim(2, "w1", 0);
    r.url("a1", 2, secret(kUrl));
    r.pastePage("a1", 2, secret(kClaudePaste));
    r.opened(2, "w1");
    CHECK(r.callback(2, "w1", secret(kCallback)).replays.size() == 1 && !r.offersFor("w1")[0].codeWanted);
    why.clear();
    CHECK(r.code(2, "w1", secret(kPasted), &why).codes.empty() && holds(why, "No sign-in is waiting"));
    // An ended flow's page is gone from every offer.
    r.exited("a1", 2, "it exited 1");
    CHECK(r.offers().empty());
    // An Antigravity flow takes no claude page.
    sync::SignInDesk g;
    g.need(3, "g1", "antigravity");
    g.claim(3, "w1", 0);
    g.url("g1", 3, secret(kGoogle));
    CHECK(!g.pastePage("g1", 3, secret(kClaudePaste)).changed && !g.offersFor("w1")[0].codeWanted);
}

void claude_paste_opener() {
    const std::string account = "a1";
    sync::SignInOffer o{1, "a1", "claude", "w1", "studio", secret(kUrl), true, true, secret(kClaudePaste)};
    // On another machine than the server (an iPhone, an Android tablet, a Linux window over the tailnet): the paste
    // page, no gate, and the code is asked for in this window.
    sync::SignInOpener remote("w1");
    remote.received({o});
    sync::SignInOpener::Step s = remote.next(sameNever, nullptr, &account);
    CHECK(s.kind == sync::SignInOpener::Step::Kind::Open && !s.gate && s.paste && s.url.bytes() == kClaudePaste &&
          remote.gate() == 0 && remote.pasting().contains(1));
    // On the server's machine: the URL, whose redirect its listener takes; nothing to paste.
    sync::SignInOpener local("w1");
    local.received({o});
    s = local.next(sameAlways, nullptr, &account);
    CHECK(s.kind == sync::SignInOpener::Step::Kind::Open && !s.gate && !s.paste && s.url.bytes() == kUrl &&
          !local.pasting().contains(1));
    // A server from before the page (no pasteUrl): a remote window binds its gate, as before.
    o.pasteUrl.clear();
    o.codeWanted = false;
    sync::SignInOpener older("w1");
    older.received({o});
    s = older.next(sameNever, nullptr, &account);
    CHECK(s.kind == sync::SignInOpener::Step::Kind::Open && s.gate && !s.paste && s.url.bytes() == kUrl);
    // A paste page that is not Claude's: refused, nothing opened.
    o.pasteUrl = secret(kGoogle);
    sync::SignInOpener bad("w1");
    bad.received({o});
    CHECK(bad.next(sameNever, nullptr, &account).kind == sync::SignInOpener::Step::Kind::Refused);
}

// `claude auth login` asks for the code by its own terminal (CodeHandoff::askedByTerminal): only after the URL, once,
// and never after the code.
void claude_paste_runner() {
    sync::CodeHandoff h;
    CHECK(!h.askedByTerminal() && !h.asked());
    CHECK(h.heard(kUrl, false) == sync::CodeHandoff::Said::Url);
    CHECK(h.askedByTerminal() && h.asked() && !h.askedByTerminal());
    CHECK(h.take(1, 1, false, secret(kPasted)) && !h.askedByTerminal());
}

// Grok's and Muse's device flows from another machine (models/SignInPaste.tla Device): the vendor's own page, its code
// shown, opened by a window anywhere; nothing pasted back.
const std::string kPortal = "http://127.0.0.1:5000/nexus-signin/" + std::string(64, 'a');
const std::string kGrokPage = "https://accounts.x.ai/device?user_code=FXTR-0001";
const std::string kMusePage = "https://auth.meta.com/oauth/device/?user_code=WXYZ-7890";
const std::string kCodexPage = "https://auth.openai.com/codex/device?user_code=QX7P-4JK2N";

void device_urls() {
    CHECK(sync::signsInOnDevicePage("grok") && sync::signsInOnDevicePage("muse") && sync::signsInOnDevicePage("codex") &&
          !sync::signsInOnDevicePage("claude") && !sync::signsInOnDevicePage("antigravity"));
    CHECK(sync::alwaysOnDevicePage("grok") && sync::alwaysOnDevicePage("muse") && !sync::alwaysOnDevicePage("codex"));
    CHECK(sync::devicePage("codex", kCodexPage) && !sync::devicePage("grok", kCodexPage) &&
          !sync::devicePage("codex", "https://auth.openai.com/oauth/authorize?user_code=QX7P-4JK2N") &&
          !sync::devicePage("codex", "https://auth.openai.com/codex/devices?user_code=QX7P-4JK2N"));
    CHECK(sync::devicePage("grok", kGrokPage) && sync::devicePage("muse", kMusePage));
    CHECK(sync::deviceCode(kGrokPage) == "FXTR-0001" && sync::deviceCode(kMusePage) == "WXYZ-7890");
    // Another vendor's host, another provider, no code, a bad code, a fragment, plain http: refused.
    CHECK(!sync::devicePage("grok", kMusePage) && !sync::devicePage("muse", kGrokPage) &&
          !sync::devicePage("codex", kGrokPage) && !sync::devicePage("claude", kGrokPage));
    CHECK(!sync::devicePage("grok", "https://accounts.x.ai/device") &&
          !sync::devicePage("grok", "https://accounts.x.ai/device?user_code=fx") &&
          !sync::devicePage("grok", "https://accounts.x.ai/device?user_code=FXTR-0001#x") &&
          !sync::devicePage("grok", "http://accounts.x.ai/device?user_code=FXTR-0001") &&
          !sync::devicePage("grok", "https://accounts.x.ai.evil.test/device?user_code=FXTR-0001") &&
          !sync::devicePage("grok", "https://accounts.x.ai?user_code=FXTR-0001"));
    CHECK(sync::deviceCode("https://accounts.x.ai/device?user_code=-FXTR").empty() &&
          sync::deviceCode("https://accounts.x.ai/device?user_code=FX%20TR-1").empty());
    sync::SignInTarget t;
    CHECK(sync::parseOfferedSignInUrl("grok", kGrokPage, &t) && t.port == 0 &&
          !sync::parseOfferedSignInUrl("grok", kMusePage, &t));
}

void device_desk() {
    sync::SignInDesk d;
    std::string why;
    d.need(1, "g1", "grok");
    d.claim(1, "w1", 0);
    CHECK(!d.pastePage("g1", 1, secret(kGrokPage)).changed);     // before the private page: late
    d.url("g1", 1, secret(kPortal));
    // Not its vendor's page: dropped.
    CHECK(!d.pastePage("g1", 1, secret(kMusePage)).changed && !d.pastePage("g1", 1, secret(kClaudePaste)).changed);
    const sync::SignInEffects e = d.pastePage("g1", 1, secret(kGrokPage));
    CHECK(e.changed);
    for (const std::string& l : e.log) {
        CHECK(!holds(l, "FXTR") && !holds(l, "x.ai"));
    }
    // The holder alone sees the page; nothing is asked of any window, and no code reaches the process.
    CHECK(d.offersFor("w1")[0].pasteUrl.bytes() == kGrokPage && !d.offersFor("w1")[0].codeWanted &&
          d.offersFor("w1")[0].url.bytes() == kPortal && d.offersFor("w2")[0].pasteUrl.empty());
    CHECK(!d.pastePage("g1", 1, secret(kGrokPage)).changed);
    CHECK(d.code(1, "w1", secret(kPasted), &why).codes.empty() && !why.empty());
    CHECK(d.codeWanted("g1", 1).log.size() == 1 && !d.offersFor("w1")[0].codeWanted);
    // Muse's, the same.
    sync::SignInDesk m;
    m.need(2, "m1", "muse");
    m.claim(2, "w1", 0);
    m.url("m1", 2, secret(kPortal));
    CHECK(m.pastePage("m1", 2, secret(kMusePage)).changed && m.offersFor("w1")[0].pasteUrl.bytes() == kMusePage &&
          !m.offersFor("w1")[0].codeWanted);
    // Codex started from the server's machine: its browser flow (f484b8b8), no device page taken.
    sync::SignInDesk c;
    c.need(3, "c1", "codex");
    c.claim(3, "w1", 0);
    CHECK(c.startOf(3) && !c.startOf(3)->first && c.startOf(3)->second == "w1");
    c.url("c1", 3, secret(kPortal));
    CHECK(!c.pastePage("c1", 3, secret(kCodexPage)).changed && c.offersFor("w1")[0].pasteUrl.empty());
    CHECK(!c.pastePage("c1", 3, secret(kGrokPage)).changed);
}

// Codex from a window off the server's machine (models/SignInPaste.tla DeviceOff): the claim that starts the flow says
// so, the flow runs Codex's device flow (server.cpp: enroll.py --device), and OpenAI's page is offered as Grok's is.
void codex_device_desk() {
    sync::SignInDesk d;
    std::string why;
    d.need(1, "c1", "codex");
    d.claim(1, "w2", 0, true);
    CHECK(d.startOf(1) && d.startOf(1)->first && d.startOf(1)->second == "w2");
    d.url("c1", 1, secret(kPortal));
    CHECK(!d.pastePage("c1", 1, secret(kGrokPage)).changed);
    CHECK(d.pastePage("c1", 1, secret(kCodexPage)).changed && d.offersFor("w2")[0].pasteUrl.bytes() == kCodexPage &&
          !d.offersFor("w2")[0].codeWanted && d.offersFor("w1")[0].pasteUrl.empty());
    CHECK(d.code(1, "w2", secret(kPasted), &why).codes.empty() && !why.empty());
    // A later claim's flag changes nothing: the flow's kind is its starter's.
    sync::SignInDesk later;
    later.need(2, "c1", "codex");
    later.claim(2, "w1", 0, false);
    later.windowGone("w1");
    later.claim(2, "w2", 0, true);
    CHECK(later.startOf(2) && !later.startOf(2)->first);
    // Grok and Muse are device flows whatever the claim says.
    sync::SignInDesk g;
    g.need(3, "g1", "grok");
    g.claim(3, "w1", 0, false);
    CHECK(g.startOf(3) && g.startOf(3)->first);
    // Codex's refusal of its device flow (enroll.py's status 24) is said plainly; a browser flow's 24 is not taken for it.
    const sync::SignInEffects refused = d.exited("c1", 1, "it exited 24");
    CHECK(refused.notes.size() == 1 && holds(refused.notes[0].text, "device code login is not enabled"));
    sync::SignInDesk b;
    b.need(4, "c1", "codex");
    b.claim(4, "w1", 0, false);
    const sync::SignInEffects plain = b.exited("c1", 4, "it exited 24");
    CHECK(plain.notes.size() == 1 && !holds(plain.notes[0].text, "device code"));
}

// The hub hands a claim's offMachine to the desk (Hub::apply, SignInClaim): the Codex flow it starts is the device flow
// only when the claim says so, which the server's start hook reads (server.cpp: enroll.py --device).
void codex_device_hub() {
    CHECK(sync::helperFlags("codex", true) == std::vector<std::string>{"--device"});
    CHECK(sync::helperFlags("codex", false).empty() && sync::helperFlags("grok", true).empty());
    // The flag crosses the link (Action.off_machine, schema/Nexus.schema).
    for (const bool off : {false, true}) {
        sync::Action a;
        a.num = 7;
        a.kind = sync::ActionKind::SignInClaim;
        a.text = "w1";
        a.pastesCode = true;
        a.offMachine = off;
        int unknown = 0;
        const auto back = sync::codec::readActionsTables(sync::codec::writeActionsTables(7, {a}, 0), &unknown);
        CHECK(back.size() == 1 && back.front().offMachine == off && back.front() == a);
    }
    for (const bool off : {false, true}) {
        store::MemFs fs;
        Keeper keeper;
        Server s(fs, keeper);
        auto registry = *s.hub->accounts();
        accounts::Account c{"cx1", "codex"};
        c.signInOnUse = true;
        registry.accounts.push_back(c);
        registry.ais.push_back(accounts::AI{"cdx", {c.name}, c.name});
        s.hub->useAccounts(registry, nullptr);
        sync::Action ensure;
        ensure.kind = sync::ActionKind::Ensure;
        ensure.aiName = "cdx";
        std::string why;
        CHECK(s.hub->apply(ensure, &why));
        sync::Action claim;
        claim.num = ++s.num;
        claim.kind = sync::ActionKind::SignInClaim;
        claim.text = "w1";
        claim.session = 2;
        claim.account = c.name;
        claim.pastesCode = true;
        claim.offMachine = off;
        CHECK(s.hub->apply(claim, &why, "c1") && s.runner.started.size() == 1);
        const auto flow = s.hub->signIns().flowOf(c.name);
        CHECK(flow && s.hub->signIns().startOf(flow->first) && s.hub->signIns().startOf(flow->first)->first == off);
    }
}

void codex_device_opener() {
    const std::string account = "c1";
    sync::SignInOffer o{1, "c1", "codex", "", "studio", {}, false, true, {}};
    // Off the machine: claimed (the window says it is off: LinkSignIn::offMachine), then OpenAI's page opens.
    sync::SignInOpener remote("w2");
    remote.received({o});
    remote.showAccount("c1");
    sync::SignInOpener::Step s = remote.next(sameNever, nullptr, nullptr);
    CHECK(s.kind == sync::SignInOpener::Step::Kind::Claim && s.id == 1);
    o.opener = "w2";
    o.url = secret(kPortal);
    o.pasteUrl = secret(kCodexPage);
    remote.received({o});
    s = remote.next(sameNever, nullptr, &account);
    CHECK(s.kind == sync::SignInOpener::Step::Kind::Open && s.devicePage && s.url.bytes() == kCodexPage && !s.gate);
}

void device_opener() {
    const std::string account = "g1";
    sync::SignInOffer o{1, "g1", "grok", "", "studio", {}, false, true, {}};
    // On another machine: the flow is claimed for the person's account, its private page waits unopened, then the
    // vendor's page opens with no gate, and nothing is pasted.
    sync::SignInOpener remote("w1");
    remote.received({o});
    remote.showAccount("g1");
    sync::SignInOpener::Step s = remote.next(sameNever, nullptr, nullptr);
    CHECK(s.kind == sync::SignInOpener::Step::Kind::Claim && s.id == 1);
    o.opener = "w1";
    o.url = secret(kPortal);
    remote.received({o});
    s = remote.next(sameNever, nullptr, &account);
    CHECK(s.kind == sync::SignInOpener::Step::Kind::None);
    o.pasteUrl = secret(kGrokPage);
    remote.received({o});
    s = remote.next(sameNever, nullptr, &account);
    CHECK(s.kind == sync::SignInOpener::Step::Kind::Open && !s.gate && s.paste && s.devicePage &&
          s.url.bytes() == kGrokPage && !s.privatePage && !remote.pasting().contains(1));
    // On the server's machine: its private page, as before.
    sync::SignInOpener local("w1");
    local.received({o});
    s = local.next(sameAlways, nullptr, &account);
    CHECK(s.kind == sync::SignInOpener::Step::Kind::Open && !s.gate && !s.devicePage && s.url.bytes() == kPortal &&
          s.privatePage);
    // A device page that is not the vendor's: refused, nothing opened.
    o.pasteUrl = secret(kMusePage);
    sync::SignInOpener wrong("w1");
    wrong.received({o});
    s = wrong.next(sameNever, nullptr, &account);
    CHECK(s.kind == sync::SignInOpener::Step::Kind::Refused);
}

void device_runner() {
    sync::CodeHandoff h;
    CHECK(h.heard("?page " + kGrokPage, false) == sync::CodeHandoff::Said::None);     // before the URL
    CHECK(h.heard(kPortal, false) == sync::CodeHandoff::Said::Url);
    CHECK(h.heard("?page " + kGrokPage, false) == sync::CodeHandoff::Said::Page);
    CHECK(h.heard("?page " + kGrokPage, false) == sync::CodeHandoff::Said::None);     // once
    CHECK(h.heard("?code", false) == sync::CodeHandoff::Said::None && !h.asked());
}

void paste() {
    claude_paste_urls();
    claude_paste_desk();
    claude_paste_opener();
    claude_paste_runner();
    device_urls();
    device_desk();
    device_opener();
    device_runner();
    codex_device_desk();
    codex_device_opener();
    codex_device_hub();
    paste_urls();
    paste_desk();
    paste_opener();
    paste_codecs();
    paste_hub();
    paste_runner();
    paste_link();
}

void leak_scan() {
    // The scan finds each made-up value inside other text, so that the leak test's silence means something.
    CHECK(leaks("x " + kToken + " y") && leaks("state " + kState.substr(4, 8)) && leaks(kCode));
    CHECK(leaks(test::LeakScan::base64(kToken, false)) && leaks(test::LeakScan::hex(kCode.substr(2, 9), true)));
    CHECK(!leaks("sign-in 1: a1: forwarded") && !leaks("https://claude.com/cai/oauth/authorize"));
}

struct Group {
    const char* name;
    void (*run)();
};

const Group kGroups[] = {
    {"urls", urls}, {"desk", desk}, {"opener", opener}, {"gate", gate}, {"scanner", scanner},
    {"codecs", codecs}, {"hub", [] { hub(); codexPickerChecksEnrollment(); hub_slot_enrollment(); hub_enrolled(); signOut(); }}, {"hub_switch", [] { hubSwitch(); hubEnrolledAs(); hubSignInRefusalsLogOnly(); }}, {"hub_late", hub_late}, {"hub_check_login", hub_check_login}, {"hub_older", hub_older}, {"hub_notice_once", hub_notice_once}, {"hub_own_email", hub_own_email}, {"hub_restart_no_card", hub_restart_no_card}, {"hub_select_no_card", hub_select_no_card}, {"leak", leak}, {"leak_scan", leak_scan},
    {"paste", paste},
    {"window_later", [] { windowLater("claude"); windowLater("antigravity"); }},
};

} // namespace

int main(int argc, char** argv) {
    if ((argc == 4 || argc == 5) && std::strcmp(argv[2], "6") == 0) {
        // tlc_test SIMPLEWALK: provider, six fixed events, destination and optional reversed witness.
        const std::string provider = argv[1];
        if (provider != "claude" && provider != "antigravity") return 2;
        if (argc == 5 && std::strcmp(argv[4], "--faulty-early") != 0) return 2;
        std::string trace;
        windowLater(provider, &trace, argc == 5);
        std::ofstream out(argv[3]);
        out << "---- MODULE WindowLaterTraceData ----\nTrace == <<\n" << trace << "\n>>\n====\n";
        out.close();
        return out && !failures ? 0 : 1;
    }
    bool ran = false;
    for (const Group& g : kGroups) {
        if (argc > 1 && std::strcmp(argv[1], g.name) != 0) {
            continue;
        }
        g.run();
        ran = true;
    }
    if (!ran) {
        std::fprintf(stderr, "signin_test: no group %s\n", argc > 1 ? argv[1] : "");
        return 2;
    }
    if (failures != 0) {
        std::fprintf(stderr, "signin_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("signin_test: ok\n");
    return 0;
}
