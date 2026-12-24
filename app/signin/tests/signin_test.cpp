// The sign-in's pure parts (signin.h): the URLs each provider may send a browser to and the callback's parsing, the
// server's desk, the window's opener, the one-shot gate, and the scanners of a login program's terminal. v1.0.80's
// tests/server/signin_test.cpp, the groups that need no hub: no time, no sockets, no processes, no files.
//
//   signin_test [group]

#include "leak_scan.h"
#include "secrets.h"
#include "signin.h"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <optional>
#include <string>
#include <string_view>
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

signin::SecretValue secret(const std::string& s) {
    return signin::SecretValue(s);
}

const std::string kGoogle = "https://accounts.google.com/o/oauth2/auth?access_type=offline&client_id=fake-client"
                            "&redirect_uri=https%3A%2F%2Fantigravity.google%2Foauth-callback&state=" + kState;

const std::string kPasted = "4/0AfakePqZ8wX3cV6bN9mA2sD5fG7hJ1kL4pO0iUyTrEwQ";

const std::string kClaudePaste = "https://claude.ai/oauth/authorize?z-fakePgQm8vTrXw4kGdHbN2pL7cJ9sZ1aE6";

const std::string kPortal = "http://127.0.0.1:5000/nexus-signin/" + std::string(64, 'a');

const std::string kGrokPage = "https://accounts.x.ai/device?user_code=FXTR-0001";

const std::string kMusePage = "https://auth.meta.com/oauth/device/?user_code=WXYZ-7890";

const std::string kCodexPage = "https://auth.openai.com/codex/device?user_code=QX7P-4JK2N";

void urls() {
    signin::SignInTarget t;
    // The choose-the-account form of Claude's sign-in (the owner, 2026-12-01, of the authorize page taking the browser's
    // own Claude session without a word: "it's a footgun"): Claude's login page with the email filled in, returning to
    // the authorize page with the same query less the hint. The address claude.ai itself sends a browser with no
    // session to has this shape.
    const std::string authorize = "code=true&client_id=c1&response_type=code&redirect_uri=http%3A%2F%2Flocalhost%3A"
                                  "49862%2Fcallback&scope=user%3Aprofile+user%3Ainference&state=S1";
    const std::string chosen = "https://claude.ai/login?email=pat%40example.com&selectAccount=true&returnTo="
        "%2Foauth%2Fauthorize%3Fcode%3Dtrue%26client_id%3Dc1%26response_type%3Dcode%26redirect_uri%3Dhttp%253A%252F"
        "%252Flocalhost%253A49862%252Fcallback%26scope%3Duser%253Aprofile%2Buser%253Ainference%26state%3DS1";
    for (const std::string page : {"https://claude.com/cai/oauth/authorize?", "https://claude.ai/oauth/authorize?"}) {
        CHECK(signin::claudeChooseAccountUrl(page + authorize + "&login_hint=other%40example.test",
                                           "pat@example.com") == chosen);
        CHECK(signin::claudeChooseAccountUrl(page + "login_hint=x%40y&" + authorize, "pat@example.com") == chosen);
        CHECK(signin::claudeChooseAccountUrl(page + authorize, "pat@example.com") == chosen);
    }
    // Its host is one a Claude sign-in may open, and what comes back from it is the authorize page as it was.
    CHECK(signin::urlHost(chosen) == "claude.ai");
    CHECK(signin::queryValue(chosen.substr(chosen.find('?') + 1), "returnTo") == "/oauth/authorize?" + authorize);
    CHECK(signin::queryValue(chosen.substr(chosen.find('?') + 1), "email") == "pat@example.com");
    // Left as it is: no email, another page or host, a fragment, an empty query.
    for (const std::string& same : {std::string("https://claude.com/cai/oauth/authorize?") + authorize,
                                    std::string("https://platform.claude.com/oauth/authorize?") + authorize,
                                    std::string("https://claude.com/other?") + authorize,
                                    std::string("https://claude.ai.example.test/oauth/authorize?") + authorize,
                                    std::string("https://claude.ai/oauth/authorize?") + authorize + "#frag",
                                    std::string("https://claude.ai/oauth/authorize?")}) {
        const bool first = same == std::string("https://claude.com/cai/oauth/authorize?") + authorize;
        CHECK(signin::claudeChooseAccountUrl(same, first ? "" : "pat@example.com") == same);
    }
    CHECK(signin::parseSignInUrl("claude", kUrl, &t));
    CHECK(t.port == 54545 && t.path == "/callback" && t.state.bytes() == kState);
    CHECK(signin::parseSignInUrl("claude", "https://claude.ai/a?redirect_uri=http://127.0.0.1:9/cb/x&state=s", &t));
    CHECK(t.port == 9 && t.path == "/cb/x" && t.state.bytes() == "s");
    CHECK(signin::parseSignInUrl("claude", "https://platform.claude.com/a?redirect_uri=http%3A%2F%2Flocalhost%3A80&state=s",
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
        CHECK(!signin::parseSignInUrl("claude", bad, &t));
    }
    // The hosts: the one list per harness, compared byte for byte, at the server and in the window alike. Refused: a
    // look-alike in each form (userinfo before the host, a trailing dot, upper case, punycode, a host that only starts
    // or ends with the right name, a port), another host, and every host for a provider with no sign-in.
    const std::string rest = "/cai/oauth/authorize?redirect_uri=http://localhost:9/cb&state=s";
    for (const std::string& host : {"claude.com", "platform.claude.com", "claude.ai"}) {
        CHECK(signin::signInHostAllowed("claude", host) && signin::parseSignInUrl("claude", "https://" + host + rest, &t));
        CHECK(!signin::signInHostAllowed("codex", host) && !signin::parseSignInUrl("codex", "https://" + host + rest, &t));
    }
    for (const std::string& host : {"claude.com@evil.example", "evil.example@claude.com", "user:pw@claude.com",
                                    "claude.com.", "CLAUDE.COM", "Claude.com", "xn--claude-9ta.com", "xn--clude-dva.com",
                                    "claude.com.evil.example", "claude.community", "evilclaude.com", "claude.com:443",
                                    "claude.com:8443", "claude.co", "anthropic.com", "", "claude.com\\@evil.example",
                                    "claude.com%2eevil.example"}) {
        CHECK(!signin::parseSignInUrl("claude", "https://" + host + rest, &t));
    }
    CHECK(signin::urlHost("https://a.example:1/x?y") == "a.example:1" && signin::urlHost("https://u@h?q") == "u@h" &&
          signin::urlHost("https://h#f") == "h" && signin::urlHost("http://h/").empty());
    // The compare: equal bytes only, lengths aside.
    CHECK(signin::sameBytes(kState, kState) && !signin::sameBytes(kState, kOtherState) &&
          !signin::sameBytes(kState, kState + "x") && !signin::sameBytes("", "a") && signin::sameBytes("", ""));
    CHECK(signin::isQueryBytes(kCallback) && !signin::isQueryBytes(kCallback + "\r\nX: y") &&
          !signin::isQueryBytes("code=a b") && !signin::isQueryBytes("code=a\tb") && !signin::isQueryBytes("code=\x7f"));
    CHECK(signin::queryValue("a=1&b=x%20y+z&c", "b") == "x y z");
    CHECK(signin::queryValue("a=1&b=2", "c").empty() && signin::queryValue("ab=1&b=2", "b") == "2");
    CHECK(signin::queryValue("a=%zz%4", "a") == "%zz%4");

    CHECK(signin::isClaimToken("abc123") && !signin::isClaimToken("") && !signin::isClaimToken("a-b") &&
          !signin::isClaimToken(std::string(signin::kSignInTokenBytes + 1, 'a')));
    CHECK(kToken.size() == signin::kSubscriptionTokenBytes && kApiKey.size() == signin::kSubscriptionTokenBytes);
    CHECK(signin::isSubscriptionToken(secret(kToken)) && !signin::isSubscriptionToken(secret(kApiKey)));
    CHECK(!signin::isSubscriptionToken(secret("sk-ant-oat01-short")) &&
          !signin::isSubscriptionToken(secret(kToken + " trailing")));
    // Its exact shape: "sk-ant-oat01-" and token bytes, kSubscriptionTokenBytes (108) in all, not one more or fewer.
    CHECK(!signin::isSubscriptionToken(secret("sk-ant-oat02-" + kToken.substr(13))) &&
          !signin::isSubscriptionToken(secret("sk-ant-oatx1-" + kToken.substr(13))) &&
          !signin::isSubscriptionToken(secret(kToken + std::string(256, 'q'))) &&
          signin::isSubscriptionToken(secret("sk-ant-oat01-" + std::string(95, 'q'))) &&
          !signin::isSubscriptionToken(secret("sk-ant-oat01-" + std::string(96, 'q'))) &&
          !signin::isSubscriptionToken(secret("sk-ant-oat01-" + std::string(94, 'q'))) &&
          !signin::isSubscriptionToken(secret("sk-ant-oat01-" + std::string(94, 'q') + " ")) &&
          !signin::isSubscriptionToken(secret(kToken.substr(0, 107) + "!")));

    // Same machine: a loopback server, or the server's host name the window's own (first label, case aside).
    CHECK(signin::sameMachine("localhost", "", "") && signin::sameMachine("me@127.0.0.1", "", ""));
    CHECK(signin::sameMachine("[::1]:22", "", "") && signin::sameMachine("localhost:2222", "", ""));
    CHECK(signin::sameMachine("studio", "Studio.local", "studio") && signin::sameMachine("x", "studio", "STUDIO.lan"));
    CHECK(!signin::sameMachine("studio", "studio.local", "laptop") && !signin::sameMachine("studio", "", ""));
}

void desk() {
    signin::SignInDesk d;
    d.setHost("studio.local");
    // Needed: offered, no process yet; a second need for the account changes nothing.
    signin::SignInEffects e = d.need(1, "a1", "claude");
    CHECK(e.changed && e.start.empty() && d.live("a1") && d.stateOf(1) == signin::SignInState::Needed);
    CHECK(e.log.size() == 1 && holds(e.log[0], "sign-in 1: a1: needed") && e.notes.size() == 1);
    e = d.need(2, "a1", "claude");
    CHECK(!e.changed && e.log.empty() && !d.stateOf(2));
    std::vector<signin::SignInOffer> o = d.offers();
    CHECK(o.size() == 1 && o[0].id == 1 && o[0].account == "a1" && o[0].opener.empty() && o[0].host == "studio.local" &&
          o[0].url.empty());
    // A claim with a bad token is late; a claim of a needed flow starts its process, due in 10 minutes.
    e = d.claim(1, "a-b", 1000);
    CHECK(!e.changed && e.start.empty() && d.stateOf(1) == signin::SignInState::Needed);
    e = d.claim(1, "w1", 1000);
    CHECK(e.changed && e.start.size() == 1 && e.start[0].id == 1 && e.start[0].account == "a1");
    CHECK(d.stateOf(1) == signin::SignInState::Started && d.deadline() == 1000 + signin::kSignInDeadlineMs);
    // A second window's claim, and the same window's again, start nothing.
    e = d.claim(1, "w2", 1001);
    CHECK(e.start.empty() && !e.changed && d.offers()[0].opener == "w1");
    e = d.claim(1, "w1", 1001);
    CHECK(e.start.empty() && !e.changed);
    // Opened before its URL: late. A URL for another flow id: late.
    CHECK(d.opened(1, "w1").log.size() == 1 && d.stateOf(1) == signin::SignInState::Started);
    CHECK(!d.url("a1", 9, secret(kUrl)).changed && d.stateOf(1) == signin::SignInState::Started);
    // The URL: offered to its holder (offers() carries it; the hub strips it for every other link).
    e = d.url("a1", 1, secret(kUrl));
    CHECK(e.changed && d.stateOf(1) == signin::SignInState::UrlSent);
    o = d.offers();
    CHECK(o.size() == 1 && o[0].url.bytes() == kUrl && o[0].opener == "w1");
    // Opened by another window: late; by its holder: waiting.
    CHECK(!d.opened(1, "w2").changed && d.stateOf(1) == signin::SignInState::UrlSent);
    CHECK(d.opened(1, "w1").changed && d.stateOf(1) == signin::SignInState::Waiting);
    // Callbacks: from another window, with another state, with neither code nor error: dropped, nothing replayed.
    CHECK(d.callback(1, "w2", secret(kCallback)).replays.empty());
    CHECK(d.callback(1, "w1", secret("code=" + kCode + "&state=" + kOtherState)).replays.empty());
    CHECK(d.callback(1, "w1", secret("state=" + kState)).replays.empty());
    CHECK(d.stateOf(1) == signin::SignInState::Waiting);
    // The matching one: replayed once, to the URL's own redirect.
    e = d.callback(1, "w1", secret(kCallback));
    CHECK(e.replays.size() == 1 && e.replays[0].query.bytes() == kCallback && e.replays[0].target.port == 54545 &&
          e.replays[0].target.path == "/callback" && d.stateOf(1) == signin::SignInState::CallbackForwarded);
    CHECK(d.callback(1, "w1", secret(kCallback)).replays.empty());
    // The token: captured, the flow ends, its process is ended, nothing is needed again.
    signin::SignInEffects p;
    CHECK(d.printed("a1", &p) == 1 && d.stateOf(1) == signin::SignInState::Captured && !d.live("a1"));
    CHECK(p.stop == std::vector<std::string>{"a1"} && p.needAgain.empty() && p.changed && d.offers().empty());
    CHECK(!d.deadline());
    // A login printed with no flow running is late: kept (the caller stores it), and a needed flow for the account,
    // made when the last ended, is dropped; nothing is needed again.
    signin::SignInEffects none;
    CHECK(d.printed("a1", &none) == 0 && none.log.size() == 1 && holds(none.log[0], "kept") && none.stop.empty());
    d.need(20, "a1", "claude");
    signin::SignInEffects late;
    CHECK(d.printed("a1", &late) == 0 && d.stateOf(20) == signin::SignInState::Dropped && !d.live("a1") &&
          late.needAgain.empty() && late.stop.empty() && late.changed);

    // Endings: a declined page (the replayed callback carried an error) is cancelled; any other exit failed; each
    // leaves the account needing a fresh flow.
    d.need(3, "a2", "claude");
    d.claim(3, "w1", 2000);
    d.url("a2", 3, secret(kUrl));
    d.opened(3, "w1");
    d.callback(3, "w1", secret("error=access_denied&state=" + kState));
    e = d.exited("a2", 3, "it exited 1");
    CHECK(d.stateOf(3) == signin::SignInState::Cancelled && e.needAgain == std::vector<std::string>{"a2"} &&
          e.stop.empty() && e.notes.size() == 1 && holds(e.notes[0].text, "declined"));
    d.need(4, "a2", "claude");
    d.claim(4, "w1", 2000);
    e = d.exited("a2", 4, "it exited 1");
    CHECK(d.stateOf(4) == signin::SignInState::Failed && e.needAgain == std::vector<std::string>{"a2"});
    // A URL that is not a sign-in URL with a local redirect fails the flow, its process ended.
    d.need(5, "a2", "claude");
    d.claim(5, "w1", 2000);
    e = d.url("a2", 5, secret("https://claude.com/?redirect_uri=http://evil.example:1/x&state=s"));
    CHECK(d.stateOf(5) == signin::SignInState::Failed && e.stop == std::vector<std::string>{"a2"});
    // A URL to a host not on the provider's list fails the flow the same way, with a plain line.
    d.need(10, "a2", "claude");
    d.claim(10, "w1", 2000);
    e = d.url("a2", 10, secret("https://claude.com.evil.example/oauth/authorize?redirect_uri=http://localhost:9/cb"
                               "&state=" + kState));
    CHECK(d.stateOf(10) == signin::SignInState::Failed && e.stop == std::vector<std::string>{"a2"} &&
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
    CHECK(d.stateOf(11) == signin::SignInState::Waiting && d.callback(11, "w1", secret(kCallback)).replays.size() == 1);
    d.signedIn("a2");
    // The deadline: past it the flow expires and its process is ended; not before.
    d.need(6, "a2", "claude");
    d.claim(6, "w1", 3000);
    CHECK(d.expire(3000 + signin::kSignInDeadlineMs - 1).log.empty() && d.stateOf(6) == signin::SignInState::Started);
    e = d.expire(3000 + signin::kSignInDeadlineMs);
    CHECK(d.stateOf(6) == signin::SignInState::Expired && e.stop == std::vector<std::string>{"a2"} &&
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
    CHECK(d.stateOf(7) == signin::SignInState::Dropped && e.stop == std::vector<std::string>{"a2"} && e.needAgain.empty());
    d.need(8, "a1", "claude");
    d.need(9, "a2", "claude");
    d.claim(9, "w1", 5000);
    e = d.drop();
    CHECK(d.offers().empty() && e.stop == std::vector<std::string>{"a2"} && e.needAgain.empty());
    CHECK(d.stateOf(8) == signin::SignInState::Dropped && d.stateOf(9) == signin::SignInState::Dropped);
    // No line of any of it carries the URL, the state, the code.
    for (const std::string& l : e.log) {
        CHECK(!leaks(l));
    }
}

bool sameNever(const signin::SignInOffer&, const void*) {
    return false;
}

bool sameAlways(const signin::SignInOffer&, const void*) {
    return true;
}

void opener() {
    signin::SignInOpener w("w1");
    signin::SignInOffer a{1, "a1", "claude", "", "studio", {}, false};
    signin::SignInOffer b{2, "a2", "claude", "", "studio", {}, false};
    w.received({a, b});
    // Nothing until the person shows the overlay; then one claim, of the oldest offer, and the show is spent.
    CHECK(w.next(sameNever, nullptr).kind == signin::SignInOpener::Step::Kind::None);
    w.shown();
    signin::SignInOpener::Step s = w.next(sameNever, nullptr);
    CHECK(s.kind == signin::SignInOpener::Step::Kind::Claim && s.id == 1 && !w.armed());
    CHECK(w.next(sameNever, nullptr).kind == signin::SignInOpener::Step::Kind::None);
    // Shown again: the next offer not claimed before; never the same one twice.
    w.shown();
    s = w.next(sameNever, nullptr);
    CHECK(s.kind == signin::SignInOpener::Step::Kind::Claim && s.id == 2);
    w.shown();
    CHECK(w.next(sameNever, nullptr).kind == signin::SignInOpener::Step::Kind::None && w.armed());
    // Its URL arrives: opened once, with the gate first (another machine).
    a.opener = "w1";
    a.url = secret(kUrl);
    b.opener = "w9";
    w.received({a, b});
    s = w.next(sameNever, nullptr);
    CHECK(s.kind == signin::SignInOpener::Step::Kind::Open && s.id == 1 && s.url.bytes() == kUrl && s.gate &&
          s.target.port == 54545 && s.target.state.bytes() == kState && w.gate() == 1);
    CHECK(w.next(sameNever, nullptr).kind == signin::SignInOpener::Step::Kind::None);
    // The flow leaves the state: the gate closes. Reconnected, nothing is claimed or opened twice.
    w.received({b});
    CHECK(w.gate() == 0);
    w.lost();
    CHECK(w.view().empty() && !w.armed() && w.claimed().size() == 2 && w.opened().size() == 1);
    w.received({a});
    w.shown();
    CHECK(w.next(sameNever, nullptr).kind == signin::SignInOpener::Step::Kind::None);
    // On the server's machine: opened with no gate.
    signin::SignInOpener local("w2");
    signin::SignInOffer c{3, "a1", "claude", "w2", "studio", secret(kUrl), false};
    local.received({c});
    s = local.next(sameAlways, nullptr);
    CHECK(s.kind == signin::SignInOpener::Step::Kind::Open && !s.gate && local.gate() == 0);
    // An offer whose URL another window holds, or a URL that does not parse, is never opened.
    signin::SignInOpener other("w3");
    other.received({c});
    CHECK(other.next(sameAlways, nullptr).kind == signin::SignInOpener::Step::Kind::None);
    // A URL that does not parse, or to a host not on the provider's list (the window's own check, as the server's):
    // refused, once, opened never, no gate; the window says so.
    signin::SignInOpener bad("w4");
    bad.received({signin::SignInOffer{4, "a1", "claude", "w4", "studio", secret("https://x.example/?state=s"), false},
                  signin::SignInOffer{5, "a2", "claude", "w4", "studio",
                                    secret("https://claude.com.evil.example/cai/oauth/authorize?redirect_uri="
                                           "http://localhost:9/cb&state=" + kState), false}});
    s = bad.next(sameNever, nullptr);
    CHECK(s.kind == signin::SignInOpener::Step::Kind::Refused && s.id == 4 && s.url.empty() && !s.gate &&
          bad.gate() == 0);
    s = bad.next(sameNever, nullptr);
    CHECK(s.kind == signin::SignInOpener::Step::Kind::Refused && s.id == 5 && s.url.empty() && bad.gate() == 0);
    CHECK(bad.next(sameNever, nullptr).kind == signin::SignInOpener::Step::Kind::None);
    // Two flows held by one window on another machine: the second page waits, unopened, while the first's gate waits
    // for its callback; it opens, with the gate, once that gate closes (models/SignIn.tla GateForEveryPage). A page
    // that needs no gate opens at once.
    signin::SignInOpener two("w5");
    const std::string url2 = "https://claude.com/cai/oauth/authorize?redirect_uri=http://localhost:54546/callback"
                             "&state=" + kOtherState;
    const signin::SignInOffer f1{6, "a1", "claude", "w5", "studio", secret(kUrl)};
    const signin::SignInOffer f2{7, "a2", "claude", "w5", "studio", secret(url2)};
    two.received({f1, f2});
    s = two.next(sameNever, nullptr);
    CHECK(s.kind == signin::SignInOpener::Step::Kind::Open && s.id == 6 && s.gate && two.gate() == 6);
    CHECK(two.next(sameNever, nullptr).kind == signin::SignInOpener::Step::Kind::None && two.opened().count(7) == 0);
    CHECK(two.next(sameAlways, nullptr).kind == signin::SignInOpener::Step::Kind::Open && two.gate() == 6);
    signin::SignInOpener queued("w5");
    queued.received({f1, f2});
    CHECK(queued.next(sameNever, nullptr).id == 6 && queued.next(sameNever, nullptr).kind ==
          signin::SignInOpener::Step::Kind::None);
    queued.gateClosed();
    s = queued.next(sameNever, nullptr);
    CHECK(s.kind == signin::SignInOpener::Step::Kind::Open && s.id == 7 && s.gate && s.target.port == 54546 &&
          s.target.state.bytes() == kOtherState && queued.gate() == 7);
    // The first flow leaving the state closes its gate too, and the second opens.
    signin::SignInOpener left("w5");
    left.received({f1, f2});
    CHECK(left.next(sameNever, nullptr).id == 6);
    left.received({f2});
    s = left.next(sameNever, nullptr);
    CHECK(s.kind == signin::SignInOpener::Step::Kind::Open && s.id == 7 && left.gate() == 7);
    // A window with no claim token takes no part.
    signin::SignInOpener anonymous;
    anonymous.received({a});
    anonymous.shown();
    CHECK(anonymous.next(sameNever, nullptr).kind == signin::SignInOpener::Step::Kind::None);
}

std::string get(const std::string& target) {
    return "GET " + target + " HTTP/1.1\r\nHost: localhost:54545\r\nAccept: */*\r\n\r\n";
}

void gate() {
    // The gate's connections: each has its time from its accept, whatever it sends (the time an argument here); one
    // past the cap is refused, and a slot freed is taken again.
    {
        signin::GateSlots slots;
        std::size_t slot = 99;
        for (std::size_t i = 0; i < signin::GateSlots::kConnections; ++i) {
            CHECK(slots.accept(1000 + i, &slot) && slot == i);
        }
        CHECK(!slots.accept(1100, &slot) && slots.used() == signin::GateSlots::kConnections);
        CHECK(slots.expire(1000 + signin::GateSlots::kConnectionMs - 1).empty());
        CHECK((slots.expire(1000 + signin::GateSlots::kConnectionMs) == std::vector<std::size_t>{0}));
        CHECK(slots.accept(20000, &slot) && slot == 0);
        slots.release(3);
        CHECK(slots.used() == signin::GateSlots::kConnections - 1 && slots.accept(20001, &slot) && slot == 3);
        // A slot trickling bytes is no different: its deadline is its accept's.
        CHECK(slots.expire(1001 + signin::GateSlots::kConnectionMs) == std::vector<std::size_t>{1});
        // At 30000: every slot but 3 (accepted at 20001) has run out.
        CHECK(slots.expire(30000).size() == signin::GateSlots::kConnections - 2 && slots.used() == 1);
        slots.release(99);
        CHECK(slots.used() == 1);
    }
    signin::SignInTarget t;
    CHECK(signin::parseSignInUrl("claude", kUrl, &t));
    // A callback whose query holds a space or a control byte is refused (it would be replayed as it came): a space
    // inside the request target, a tab, a DEL.
    {
        signin::CallbackGate c(t);
        signin::SecretValue q;
        std::string response;
        for (const std::string& smuggled : {"GET /callback?" + kCallback + "&x=a b HTTP/1.1\r\n\r\n",
                                            "GET /callback?" + kCallback + "&x=a\tb HTTP/1.1\r\n\r\n",
                                            "GET /callback?" + kCallback + "&x=\x7f HTTP/1.1\r\n\r\n"}) {
            CHECK(c.take(smuggled, &q, &response) == signin::CallbackGate::Verdict::Refuse && q.empty() && !c.taken());
        }
    }
    signin::CallbackGate g(t);
    signin::SecretValue q;
    std::string response;
    // Partial bytes: more.
    CHECK(g.take("GET /callback?code=", &q, &response) == signin::CallbackGate::Verdict::More && q.empty());
    // Anything not its callback is "not found" and changes nothing: another path, another state, no code or error, a
    // POST, a favicon, junk, a request past the cap with no end.
    for (const std::string& stray : {get("/favicon.ico"), get("/callback?code=" + kCode + "&state=" + kOtherState),
                                     get("/callback?state=" + kState), get("/callbackx?" + kCallback),
                                     get("/?" + kCallback), "POST /callback?" + kCallback + " HTTP/1.1\r\n\r\n",
                                     std::string("\r\n\r\n"), std::string("GET\r\n\r\n"),
                                     std::string(signin::CallbackGate::kRequestBytes + 10, 'x')}) {
        response.clear();
        CHECK(g.take(stray, &q, &response) == signin::CallbackGate::Verdict::Refuse && q.empty());
        CHECK(holds(response, "404 Not Found") && !g.taken());
    }
    // The one: taken, answered plainly, its query handed over.
    CHECK(g.take(get("/callback?" + kCallback), &q, &response) == signin::CallbackGate::Verdict::Take);
    CHECK(q.bytes() == kCallback && holds(response, "200 OK") && holds(response, "Sign-in response received. Return to nexus."));
    CHECK(!leaks(response) && g.taken());
    // After the one, every request is refused, the same one too.
    signin::SecretValue again;
    CHECK(g.take(get("/callback?" + kCallback), &again, &response) == signin::CallbackGate::Verdict::Refuse &&
          again.empty());
    // An error (the person declined) is taken too, and said so.
    signin::CallbackGate d(t);
    CHECK(d.take(get("/callback?error=access_denied&state=" + kState), &q, &response) ==
          signin::CallbackGate::Verdict::Take && holds(response, "not finished"));
}

// What a token scanner fed `chunks` and then finished found: the login, or empty.
std::string scanToken(const std::vector<std::string>& chunks, signin::TokenScanner* keep = nullptr) {
    signin::TokenScanner own;
    signin::TokenScanner& s = keep != nullptr ? *keep : own;
    for (const std::string& c : chunks) {
        s.feed(c);
    }
    return s.finish() ? s.take().bytes() : std::string();
}

// What a URL scanner fed `chunks` found: the URL, or empty.
std::string scanUrl(const std::vector<std::string>& chunks) {
    signin::UrlScanner s("claude");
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
        signin::TokenScanner s;
        s.feed(text.substr(0, cut));
        s.feed(text.substr(cut));
        const std::string got = s.finish() ? s.take().bytes() : std::string();
        if (got != want) {
            std::fprintf(stderr, "  cut at %zu of %zu\n", cut, text.size());
            ok = false;
        }
    }
    signin::TokenScanner bytewise;
    for (std::size_t i = 0; i < text.size(); ++i) {
        bytewise.feed(text.substr(i, 1));
    }
    const std::string got = bytewise.finish() ? bytewise.take().bytes() : std::string();
    return ok && got == want;
}

bool urlEveryCut(std::string_view text, std::string_view want) {
    bool ok = true;
    for (std::size_t cut = 0; cut <= text.size(); ++cut) {
        signin::UrlScanner s("claude");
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
    CHECK(other.size() == signin::kSubscriptionTokenBytes);

    // The token as `claude setup-token` prints it, among colours, cursor moves, a title and the words around it, cut
    // at every place and fed a byte at a time. Nothing is taken before the output ends (finish()).
    const std::string screen = E + "[2J" + E + "[HOpening browser...\r\n" + E + "]0;claude\x07" + E +
                               "[32m\xe2\x9c\x93 Long-lived token created" + E + "[0m\r\n\r\nYour OAuth token (valid for "
                               "1 year):\r\n\r\n" + E + "[1m" + kToken + E + "[22m\r\n\r\nStore this token securely.\r\n";
    CHECK(tokenEveryCut(screen, kToken));
    {
        signin::TokenScanner s;
        s.feed(screen);
        CHECK(!s.found() && s.candidates() == 1 && s.passedOver() == 0);
        CHECK(s.finish() && s.take().bytes() == kToken);
    }
    // The line under way when the output ends stands: nothing came after it.
    CHECK(scanToken({"token: " + kToken}) == kToken);
    // A line that names the prefix alone, and a run of token bytes longer than any login, are not a token.
    CHECK(scanToken({"tokens start with sk-ant- and go on\r\n" + std::string(9000, 'a') + "\n"}).empty());

    // The exact length: one byte fewer or more is no login, and its length (never its bytes) is what passedOver() says.
    for (const std::size_t n : {signin::kSubscriptionTokenBytes - 1, signin::kSubscriptionTokenBytes + 1}) {
        signin::TokenScanner s;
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
        signin::TokenScanner s;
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
        signin::TokenScanner s;
        CHECK(scanToken({other + "\n" + kToken + "\n"}, &s) == kToken && s.candidates() == 2);
    }
    // Nothing after finish(): a second finish, or more output, changes nothing.
    {
        signin::TokenScanner s;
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
        signin::UrlScanner unended("claude");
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

bool leaksPasted(const std::string& text) {
    static const test::LeakScan scan(kPasted);
    return scan.in(text) || leaks(text);
}

void paste_urls() {
    signin::SignInTarget t;
    CHECK(signin::signsInByPastedCode("antigravity") && !signin::signsInByPastedCode("claude") &&
          !signin::signsInByPastedCode("codex"));
    CHECK(signin::enrollsByHelper("antigravity") && signin::hasSignIn("antigravity") &&
          !signin::usesLocalSignInPage("antigravity") && signin::usesLocalSignInPage("codex"));
    // The vendor's own page, any path, no gate; nothing else of Google's or anyone's.
    CHECK(signin::parseSignInUrl("antigravity", kGoogle, &t) && t == signin::SignInTarget{});
    for (const std::string& bad : {std::string("http://accounts.google.com/o/oauth2/auth"),
                                   std::string("https://accounts.google.com.evil.example/o/oauth2/auth"),
                                   std::string("https://evil.example@accounts.google.com/o/oauth2/auth"),
                                   std::string("https://accounts.google.com:443/o/oauth2/auth"),
                                   std::string("https://accounts.google.com"),
                                   std::string("https://accounts.google.com?x=1"),
                                   std::string("https://accounts.google.com/a b"),
                                   std::string("http://127.0.0.1:5000/nexus-signin/") + std::string(64, 'a'),
                                   "https://accounts.google.com/" + std::string(signin::kSignInUrlBytes, 'a')}) {
        CHECK(!signin::parseSignInUrl("antigravity", bad, &t));
    }
    // A claude URL is not an Antigravity one, nor the reverse.
    CHECK(!signin::parseSignInUrl("antigravity", kUrl, &t) && !signin::parseSignInUrl("claude", kGoogle, &t));
    // The code's shape: one token of printable ASCII, at most kSignInCodeBytes.
    CHECK(signin::isSignInCode(secret(kPasted)) && signin::isSignInCode(secret(std::string(signin::kSignInCodeBytes, 'a'))));
    for (const std::string& bad : {std::string(), std::string("a b"), std::string("a\nb"), std::string("\x7f"),
                                   std::string(signin::kSignInCodeBytes + 1, 'a'), std::string("caf\xc3\xa9")}) {
        CHECK(!signin::isSignInCode(secret(bad)));
    }
}

void paste_desk() {
    signin::SignInDesk d;
    std::string why;
    signin::SignInEffects e = d.need(1, "g1", "antigravity");
    e = d.claim(1, "w1", 0);
    CHECK(e.start.size() == 1);
    // A code before the URL, or before the process asked: refused, not consumed, in no effect.
    e = d.code(1, "w1", secret(kPasted), &why);
    CHECK(e.codes.empty() && why == signin::code_refusal::kNotYet && !e.changed);
    e = d.url("g1", 1, secret(kGoogle));
    CHECK(d.stateOf(1) == signin::SignInState::UrlSent);
    // The window holding it sees the URL, with no code wanted yet; another sees neither.
    CHECK(d.offersFor("w1")[0].url.bytes() == kGoogle && !d.offersFor("w1")[0].codeWanted);
    // The process asks: the holder alone is told, once.
    e = d.codeWanted("g1", 1);
    CHECK(e.changed && d.offersFor("w1")[0].codeWanted);
    CHECK(!d.offersFor("w2")[0].codeWanted && d.offersFor("w2")[0].url.empty() &&
          d.offersFor("w2")[0].opener == signin::kSignInHeldBy && !d.offersFor("")[0].codeWanted);
    CHECK(!d.codeWanted("g1", 1).changed && !d.codeWanted("g1", 2).changed);
    // Another window's code: refused, said so; a code for no flow: refused.
    why.clear();
    e = d.code(1, "w2", secret(kPasted), &why);
    CHECK(e.codes.empty() && why == signin::code_refusal::kOtherWindow);
    why.clear();
    e = d.code(1, "", secret(kPasted), &why);
    CHECK(e.codes.empty() && why == signin::code_refusal::kOtherWindow);
    why.clear();
    e = d.code(9, "w1", secret(kPasted), &why);
    CHECK(e.codes.empty() && why == signin::code_refusal::kNoneWaiting);
    // Not a code's shape: refused, and the flow still takes the right one.
    why.clear();
    e = d.code(1, "w1", secret("two words"), &why);
    CHECK(e.codes.empty() && why == signin::code_refusal::kNotACode && d.offersFor("w1")[0].codeWanted);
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
    CHECK(e.codes.empty() && why == signin::code_refusal::kSentAlready);
    CHECK(!d.codeWanted("g1", 1).changed);      // asked again after a code: the flow takes no second
    // The process ends; a code for an ended flow is refused.
    e = d.exited("g1", 1, "it exited 1");
    why.clear();
    e = d.code(1, "w1", secret(kPasted), &why);
    CHECK(e.codes.empty() && why == signin::code_refusal::kNoneWaiting);
    // A claude flow never takes a code.
    signin::SignInDesk c;
    c.need(5, "a1", "claude");
    c.claim(5, "w1", 0);
    c.url("a1", 5, secret(kUrl));
    CHECK(!c.codeWanted("a1", 5).changed);
    why.clear();
    CHECK(c.code(5, "w1", secret(kPasted), &why).codes.empty() && why == signin::code_refusal::kNoneWaiting);
    // A window whose link ends lets go: its code is refused; the window that takes the flow over may paste.
    signin::SignInDesk t;
    t.need(2, "g1", "antigravity");
    t.claim(2, "w1", 0);
    t.url("g1", 2, secret(kGoogle));
    t.codeWanted("g1", 2);
    t.windowGone("w1");
    why.clear();
    CHECK(t.code(2, "w1", secret(kPasted), &why).codes.empty() && why == signin::code_refusal::kOtherWindow);
    t.claim(2, "w2", 0);
    CHECK(t.offersFor("w2")[0].codeWanted);
    why.clear();
    CHECK(t.code(2, "w2", secret(kPasted), &why).codes.size() == 1 && why.empty());
}

void paste_opener() {
    // A window on another machine (same never) opens the vendor's own URL with no gate, and binds nothing.
    signin::SignInOpener w("w1");
    signin::SignInOffer g{1, "g1", "antigravity", "w1", "studio", secret(kGoogle), false};
    w.received({g});
    const std::string account = "g1";
    signin::SignInOpener::Step s = w.next(sameNever, nullptr, &account);
    CHECK(s.kind == signin::SignInOpener::Step::Kind::Open && !s.gate && s.url.bytes() == kGoogle && w.gate() == 0);
    // On the server's machine too.
    signin::SignInOpener l("w2");
    g.opener = "w2";
    l.received({g});
    s = l.next(sameAlways, nullptr, &account);
    CHECK(s.kind == signin::SignInOpener::Step::Kind::Open && !s.gate);
    // Shown with no account named, an older window claims no Antigravity flow on its own.
    signin::SignInOpener o("w3");
    g.opener.clear();
    g.url.clear();
    o.received({g});
    o.shown();
    CHECK(o.next(sameAlways, nullptr).kind == signin::SignInOpener::Step::Kind::None);
    const std::string page = "http://127.0.0.1:5000/nexus-signin/" + std::string(64, 'a');
    CHECK(signin::isLocalSignInPage(page) && !signin::isLocalSignInPage(kGoogle) &&
          !signin::isLocalSignInPage("http://127.0.0.1:5000/nexus-signin/" + std::string(63, 'a')));
}

// The runner's part (signin::CodeHandoff, what src/server/signin_runner.cpp runs on each process): the helper's messages
// parsed; the code asked for only after the URL, once, by a process that signs in by a pasted code; taken only for its
// flow, while asked, not ending, once, and only a code; written in pieces as the terminal takes them.
void paste_runner() {
    using Said = signin::CodeHandoff::Said;
    std::string_view word;
    std::string_view payload;
    CHECK(signin::parseHelperMessage("7-abc https://x\n", &word, &payload) && word == "7-abc" && payload == "https://x");
    CHECK(signin::parseHelperMessage("7-abc ?code\n", &word, &payload) && payload == "?code");
    CHECK(!signin::parseHelperMessage("7-abc https://x", &word, &payload));     // no line end
    CHECK(!signin::parseHelperMessage("7-abc\n https://x", &word, &payload));   // the space after it
    CHECK(!signin::parseHelperMessage("", &word, &payload));

    signin::CodeHandoff h;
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
    signin::CodeHandoff gone;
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
    signin::CodeHandoff other;
    CHECK(other.heard(kGoogle, false) == Said::Url && other.heard("?code", false) == Said::None);
    // A URL from the terminal counts: a helper's after it is dropped.
    signin::CodeHandoff terminal;
    CHECK(terminal.takeUrl() && !terminal.takeUrl() && terminal.heard(kGoogle, false) == Said::None);
}

void claude_paste_urls() {
    signin::SignInTarget t;
    // The short form the program prints, and the long form naming Claude's own code page; on claude.com too.
    CHECK(signin::claudePastePage(kClaudePaste));
    CHECK(signin::claudePastePage("https://claude.ai/oauth/authorize?code=true&client_id=fake&redirect_uri="
                                "https%3A%2F%2Fplatform.claude.com%2Foauth%2Fcode%2Fcallback&state=" + kState));
    CHECK(signin::claudePastePage("https://claude.com/cai/oauth/authorize?z-fake"));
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
                                   "https://claude.ai/oauth/authorize?z-" + std::string(signin::kSignInUrlBytes, 'a')}) {
        CHECK(!signin::claudePastePage(bad));
    }
    // A window takes it as a claude flow's page to open, with no gate; never as another provider's.
    CHECK(signin::parseOfferedSignInUrl("claude", kClaudePaste, &t) && t == signin::SignInTarget{});
    CHECK(!signin::parseOfferedSignInUrl("antigravity", kClaudePaste, &t) && !signin::parseSignInUrl("claude", kClaudePaste, &t));
    // The terminal's own bytes (`claude auth login` 2.1, a made-up challenge): the page in an OSC 8 hyperlink and in
    // colour, before its prompt. The paste scanner takes it; the listener's scanner does not.
    const std::string E = "\x1b";
    const std::string screen = "Opening browser to sign in\xe2\x80\xa6\r\nIf the browser didn't open, visit:\r\n" + E +
                               "]8;;" + kClaudePaste + "\x07" + E + "[94m" + kClaudePaste + E + "[39m" + E + "]8;;\x07\r\n"
                               "Paste code here if prompted > ";
    for (std::size_t cut = 0; cut <= screen.size(); ++cut) {
        signin::UrlScanner paste("claude", signin::claudePastePage);
        signin::UrlScanner listener("claude");
        paste.feed(screen.substr(0, cut));
        paste.feed(screen.substr(cut));
        listener.feed(screen);
        CHECK(paste.found() && paste.take().bytes() == kClaudePaste && !listener.found());
    }
}

void claude_paste_desk() {
    signin::SignInDesk d;
    std::string why;
    d.need(1, "a1", "claude");
    d.claim(1, "w1", 0);
    // A page before the URL: late, the flow as it was.
    signin::SignInEffects e = d.pastePage("a1", 1, secret(kClaudePaste));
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
    CHECK(d.code(1, "w2", secret(kPasted), &why).codes.empty() && why == signin::code_refusal::kOtherWindow);
    why.clear();
    e = d.code(1, "w1", secret(kPasted), &why);
    CHECK(why.empty() && e.codes.size() == 1 && e.codes[0].code.bytes() == kPasted && !d.offersFor("w1")[0].codeWanted);
    // The code went: a redirect for it (the holder opened the page, and its browser came back too) is never replayed.
    d.opened(1, "w1");
    CHECK(d.callback(1, "w1", secret(kCallback)).replays.empty());
    // The other way round: the redirect replayed, then no code is taken, and none is asked for.
    signin::SignInDesk r;
    r.need(2, "a1", "claude");
    r.claim(2, "w1", 0);
    r.url("a1", 2, secret(kUrl));
    r.pastePage("a1", 2, secret(kClaudePaste));
    r.opened(2, "w1");
    CHECK(r.callback(2, "w1", secret(kCallback)).replays.size() == 1 && !r.offersFor("w1")[0].codeWanted);
    why.clear();
    CHECK(r.code(2, "w1", secret(kPasted), &why).codes.empty() && why == signin::code_refusal::kNoneWaiting);
    // An ended flow's page is gone from every offer.
    r.exited("a1", 2, "it exited 1");
    CHECK(r.offers().empty());
    // An Antigravity flow takes no claude page.
    signin::SignInDesk g;
    g.need(3, "g1", "antigravity");
    g.claim(3, "w1", 0);
    g.url("g1", 3, secret(kGoogle));
    CHECK(!g.pastePage("g1", 3, secret(kClaudePaste)).changed && !g.offersFor("w1")[0].codeWanted);
}

void claude_paste_opener() {
    const std::string account = "a1";
    signin::SignInOffer o{1, "a1", "claude", "w1", "studio", secret(kUrl), true, true, secret(kClaudePaste)};
    // On another machine than the server (an iPhone, an Android tablet, a Linux window over the tailnet): the paste
    // page, no gate, and the code is asked for in this window.
    signin::SignInOpener remote("w1");
    remote.received({o});
    signin::SignInOpener::Step s = remote.next(sameNever, nullptr, &account);
    CHECK(s.kind == signin::SignInOpener::Step::Kind::Open && !s.gate && s.paste && s.url.bytes() == kClaudePaste &&
          remote.gate() == 0 && remote.pasting().count(1) != 0);
    // On the server's machine: the URL, whose redirect its listener takes; nothing to paste.
    signin::SignInOpener local("w1");
    local.received({o});
    s = local.next(sameAlways, nullptr, &account);
    CHECK(s.kind == signin::SignInOpener::Step::Kind::Open && !s.gate && !s.paste && s.url.bytes() == kUrl &&
          local.pasting().count(1) == 0);
    // A server from before the page (no pasteUrl): a remote window binds its gate, as before.
    o.pasteUrl.clear();
    o.codeWanted = false;
    signin::SignInOpener older("w1");
    older.received({o});
    s = older.next(sameNever, nullptr, &account);
    CHECK(s.kind == signin::SignInOpener::Step::Kind::Open && s.gate && !s.paste && s.url.bytes() == kUrl);
    // A paste page that is not Claude's: refused, nothing opened.
    o.pasteUrl = secret(kGoogle);
    signin::SignInOpener bad("w1");
    bad.received({o});
    CHECK(bad.next(sameNever, nullptr, &account).kind == signin::SignInOpener::Step::Kind::Refused);
}

// `claude auth login` asks for the code by its own terminal (CodeHandoff::askedByTerminal): only after the URL, once,
// and never after the code.
void claude_paste_runner() {
    signin::CodeHandoff h;
    CHECK(!h.askedByTerminal() && !h.asked());
    CHECK(h.heard(kUrl, false) == signin::CodeHandoff::Said::Url);
    CHECK(h.askedByTerminal() && h.asked() && !h.askedByTerminal());
    CHECK(h.take(1, 1, false, secret(kPasted)) && !h.askedByTerminal());
}

void device_urls() {
    CHECK(signin::signsInOnDevicePage("grok") && signin::signsInOnDevicePage("muse") && signin::signsInOnDevicePage("codex") &&
          !signin::signsInOnDevicePage("claude") && !signin::signsInOnDevicePage("antigravity"));
    CHECK(signin::alwaysOnDevicePage("grok") && signin::alwaysOnDevicePage("muse") && !signin::alwaysOnDevicePage("codex"));
    CHECK(signin::devicePage("codex", kCodexPage) && !signin::devicePage("grok", kCodexPage) &&
          !signin::devicePage("codex", "https://auth.openai.com/oauth/authorize?user_code=QX7P-4JK2N") &&
          !signin::devicePage("codex", "https://auth.openai.com/codex/devices?user_code=QX7P-4JK2N"));
    CHECK(signin::devicePage("grok", kGrokPage) && signin::devicePage("muse", kMusePage));
    CHECK(signin::deviceCode(kGrokPage) == "FXTR-0001" && signin::deviceCode(kMusePage) == "WXYZ-7890");
    // Another vendor's host, another provider, no code, a bad code, a fragment, plain http: refused.
    CHECK(!signin::devicePage("grok", kMusePage) && !signin::devicePage("muse", kGrokPage) &&
          !signin::devicePage("codex", kGrokPage) && !signin::devicePage("claude", kGrokPage));
    CHECK(!signin::devicePage("grok", "https://accounts.x.ai/device") &&
          !signin::devicePage("grok", "https://accounts.x.ai/device?user_code=fx") &&
          !signin::devicePage("grok", "https://accounts.x.ai/device?user_code=FXTR-0001#x") &&
          !signin::devicePage("grok", "http://accounts.x.ai/device?user_code=FXTR-0001") &&
          !signin::devicePage("grok", "https://accounts.x.ai.evil.test/device?user_code=FXTR-0001") &&
          !signin::devicePage("grok", "https://accounts.x.ai?user_code=FXTR-0001"));
    CHECK(signin::deviceCode("https://accounts.x.ai/device?user_code=-FXTR").empty() &&
          signin::deviceCode("https://accounts.x.ai/device?user_code=FX%20TR-1").empty());
    signin::SignInTarget t;
    CHECK(signin::parseOfferedSignInUrl("grok", kGrokPage, &t) && t.port == 0 &&
          !signin::parseOfferedSignInUrl("grok", kMusePage, &t));
}

void device_desk() {
    signin::SignInDesk d;
    std::string why;
    d.need(1, "g1", "grok");
    d.claim(1, "w1", 0);
    CHECK(!d.pastePage("g1", 1, secret(kGrokPage)).changed);     // before the private page: late
    d.url("g1", 1, secret(kPortal));
    // Not its vendor's page: dropped.
    CHECK(!d.pastePage("g1", 1, secret(kMusePage)).changed && !d.pastePage("g1", 1, secret(kClaudePaste)).changed);
    const signin::SignInEffects e = d.pastePage("g1", 1, secret(kGrokPage));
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
    signin::SignInDesk m;
    m.need(2, "m1", "muse");
    m.claim(2, "w1", 0);
    m.url("m1", 2, secret(kPortal));
    CHECK(m.pastePage("m1", 2, secret(kMusePage)).changed && m.offersFor("w1")[0].pasteUrl.bytes() == kMusePage &&
          !m.offersFor("w1")[0].codeWanted);
    // Codex started from the server's machine: its browser flow (f484b8b8), no device page taken.
    signin::SignInDesk c;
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
    signin::SignInDesk d;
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
    signin::SignInDesk later;
    later.need(2, "c1", "codex");
    later.claim(2, "w1", 0, false);
    later.windowGone("w1");
    later.claim(2, "w2", 0, true);
    CHECK(later.startOf(2) && !later.startOf(2)->first);
    // Grok and Muse are device flows whatever the claim says.
    signin::SignInDesk g;
    g.need(3, "g1", "grok");
    g.claim(3, "w1", 0, false);
    CHECK(g.startOf(3) && g.startOf(3)->first);
    // Codex's refusal of its device flow (enroll.py's status 24) is said plainly; a browser flow's 24 is not taken for it.
    const signin::SignInEffects refused = d.exited("c1", 1, "it exited 24");
    CHECK(refused.notes.size() == 1 && holds(refused.notes[0].text, "device code login is not enabled"));
    signin::SignInDesk b;
    b.need(4, "c1", "codex");
    b.claim(4, "w1", 0, false);
    const signin::SignInEffects plain = b.exited("c1", 4, "it exited 24");
    CHECK(plain.notes.size() == 1 && !holds(plain.notes[0].text, "device code"));
}

void codex_device_opener() {
    const std::string account = "c1";
    signin::SignInOffer o{1, "c1", "codex", "", "studio", {}, false, true, {}};
    // Off the machine: claimed (the window says it is off: LinkSignIn::offMachine), then OpenAI's page opens.
    signin::SignInOpener remote("w2");
    remote.received({o});
    remote.showAccount("c1");
    signin::SignInOpener::Step s = remote.next(sameNever, nullptr, nullptr);
    CHECK(s.kind == signin::SignInOpener::Step::Kind::Claim && s.id == 1);
    o.opener = "w2";
    o.url = secret(kPortal);
    o.pasteUrl = secret(kCodexPage);
    remote.received({o});
    s = remote.next(sameNever, nullptr, &account);
    CHECK(s.kind == signin::SignInOpener::Step::Kind::Open && s.devicePage && s.url.bytes() == kCodexPage && !s.gate);
}

void device_opener() {
    const std::string account = "g1";
    signin::SignInOffer o{1, "g1", "grok", "", "studio", {}, false, true, {}};
    // On another machine: the flow is claimed for the person's account, its private page waits unopened, then the
    // vendor's page opens with no gate, and nothing is pasted.
    signin::SignInOpener remote("w1");
    remote.received({o});
    remote.showAccount("g1");
    signin::SignInOpener::Step s = remote.next(sameNever, nullptr, nullptr);
    CHECK(s.kind == signin::SignInOpener::Step::Kind::Claim && s.id == 1);
    o.opener = "w1";
    o.url = secret(kPortal);
    remote.received({o});
    s = remote.next(sameNever, nullptr, &account);
    CHECK(s.kind == signin::SignInOpener::Step::Kind::None);
    o.pasteUrl = secret(kGrokPage);
    remote.received({o});
    s = remote.next(sameNever, nullptr, &account);
    CHECK(s.kind == signin::SignInOpener::Step::Kind::Open && !s.gate && s.paste && s.devicePage &&
          s.url.bytes() == kGrokPage && !s.privatePage && remote.pasting().count(1) == 0);
    // On the server's machine: its private page, as before.
    signin::SignInOpener local("w1");
    local.received({o});
    s = local.next(sameAlways, nullptr, &account);
    CHECK(s.kind == signin::SignInOpener::Step::Kind::Open && !s.gate && !s.devicePage && s.url.bytes() == kPortal &&
          s.privatePage);
    // A device page that is not the vendor's: refused, nothing opened.
    o.pasteUrl = secret(kMusePage);
    signin::SignInOpener wrong("w1");
    wrong.received({o});
    s = wrong.next(sameNever, nullptr, &account);
    CHECK(s.kind == signin::SignInOpener::Step::Kind::Refused);
}

void device_runner() {
    signin::CodeHandoff h;
    CHECK(h.heard("?page " + kGrokPage, false) == signin::CodeHandoff::Said::None);     // before the URL
    CHECK(h.heard(kPortal, false) == signin::CodeHandoff::Said::Url);
    CHECK(h.heard("?page " + kGrokPage, false) == signin::CodeHandoff::Said::Page);
    CHECK(h.heard("?page " + kGrokPage, false) == signin::CodeHandoff::Said::None);     // once
    CHECK(h.heard("?code", false) == signin::CodeHandoff::Said::None && !h.asked());
}

void leak_scan() {
    // The scan finds each made-up value inside other text, so that the leak test's silence means something.
    CHECK(leaks("x " + kToken + " y") && leaks("state " + kState.substr(4, 8)) && leaks(kCode));
    CHECK(leaks(test::LeakScan::base64(kToken, false)) && leaks(test::LeakScan::hex(kCode.substr(2, 9), true)));
    CHECK(!leaks("sign-in 1: a1: forwarded") && !leaks("https://claude.com/cai/oauth/authorize"));
}
} // namespace

int main(int argc, char** argv) {
    const struct { const char* name; void (*run)(); } groups[] = {
        {"urls", urls}, {"desk", desk}, {"opener", opener}, {"gate", gate}, {"scanner", scanner},
        {"paste", [] {
             paste_urls(); paste_desk(); paste_opener(); paste_runner(); claude_paste_urls(); claude_paste_desk();
             claude_paste_opener(); claude_paste_runner();
         }},
        {"device", [] {
             device_urls(); device_desk(); codex_device_desk(); codex_device_opener(); device_opener(); device_runner();
         }},
        {"leak_scan", leak_scan}};
    bool ran = false;
    for (const auto& g : groups) {
        if (argc > 1 && std::string(argv[1]) != g.name) continue;
        g.run();
        ran = true;
    }
    if (!ran) {
        std::fprintf(stderr, "signin_test: no group %s\n", argc > 1 ? argv[1] : "");
        return 2;
    }
    if (failures != 0) std::fprintf(stderr, "signin_test: %d checks failed\n", failures);
    return failures == 0 ? 0 : 1;
}
