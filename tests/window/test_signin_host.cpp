// The window's side of in-app sign-in (src/frame_host.h LinkSignIn), unit: a recording port stands in for the link,
// and the browser and the gate are the test's seams, so no URL is opened and no socket bound. The URL is made up.

#include <cstdio>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

#include "frame_host.h"
#include "sync/sessions.h"
#include "sync/signin.h"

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

const std::string kUrl = "https://claude.com/cai/oauth/authorize?code=true&client_id=fake-client"
                         "&redirect_uri=http%3A%2F%2Flocalhost%3A54545%2Fcallback&state=fakeStHostXq7wP2";

struct Recorder : LinkPort {
    std::vector<sync::Action> sent;
    bool poll(LinkState*) override { return false; }
    std::uint64_t send(sync::Action action) override { sent.push_back(std::move(action)); return sent.size(); }
};

sync::Sessions offering(const std::string& opener, const std::string& url, const std::string& host,
                        const std::string& provider = "claude", bool codeWanted = false) {
    sync::SignInOffer o;
    o.codeWanted = codeWanted;
    o.id = 3;
    o.account = provider + "-main";
    o.provider = provider;
    o.opener = opener;
    o.host = host;
    o.url = sync::SecretValue(url);
    o.codeWanted = codeWanted;
    sync::Sessions s;
    s.setOffers({o});
    return s;
}

struct Fixture {
    Recorder port;
    LinkSignIn signIn;
    std::vector<std::string> opened;
    std::vector<sync::SignInTarget> gates;
    Fixture(const std::string& serverArg, const std::string& local) {
        signIn.port = &port;
        signIn.serverArg = serverArg;
        signIn.local = local;
        signIn.opener.setToken("tokWindowA1");
        signIn.openUrl = [this](const std::string& url) { opened.push_back(url); };
        signIn.openGate = [this](const sync::SignInTarget& t) {
            gates.push_back(t);
            return std::unique_ptr<SignInGate>();
        };
    }
};

// Claude from a window on another machine than the server (an iPhone, an iPad, an Android tablet, a Linux or Mac
// window over the tailnet): the offer carries `claude auth login`'s paste page; the window opens it with no gate, the
// same code ask as Antigravity's comes up, and the code goes up once. On the server's own machine the URL opens as
// before, and no code is asked for.
void claudePasteFromAnotherMachine() {
    const std::string page = "https://claude.ai/oauth/authorize?z-fakePgHostXq7wP2";
    const std::string code = "fakeHostClaudeCodeQx7#fakeStHostXq7wP2";
    for (const bool remote : {true, false}) {
        Fixture f("studio.local", remote ? "iphone" : "studio");
        std::pair<sync::SessionId, std::string> tab{9, "claude-main"};
        f.signIn.activeTab = [&] { return tab; };
        f.signIn.claimSessions[tab.second] = tab.first;
        LinkSecrets secrets;
        secrets.port = &f.port;
        secrets.signIn = &f.signIn;
        sync::Sessions state = offering("tokWindowA1", kUrl, "studio", "claude", true);
        auto offers = state.offers();
        offers.front().pasteUrl = sync::SecretValue(page);
        state.setOffers(offers);
        f.signIn.choose("claude-main");
        f.signIn.received(state);
        f.signIn.step();
        CHECK(f.opened.size() == 1 && f.gates.empty());
        CHECK(f.port.sent.size() == 1 && f.port.sent.back().kind == sync::ActionKind::SignInOpened);
        if (remote) {
            CHECK(!f.opened.empty() && f.opened.front() == page);
            const SecretAsk* ask = secrets.showing();
            CHECK(ask != nullptr && (ask->id & LinkSecrets::kCodeAsk) != 0 && ask->account == "claude-main");
            secrets.type(code + "\n");
            secrets.submit();
            CHECK(f.port.sent.size() == 2 && f.port.sent.back().kind == sync::ActionKind::SignInCode &&
                  f.port.sent.back().secret.bytes() == code && f.port.sent.back().request == 3);
            // No "Code submitted. Waiting for Claude…" caption: the sign-in's end is the answer (the window's own
            // confirmations, 2026-12-04); red with the caption planted back in LinkSignIn::submitCode.
            CHECK(f.signIn.problem.empty());
            // Clicking the account again opens the same page, never the listener's URL.
            f.signIn.reopen(f.signIn.opener.view().front());
            CHECK(f.opened.size() == 2 && f.opened.back() == page && f.gates.empty());
        } else {
            CHECK(!f.opened.empty() && f.opened.front() == kUrl && secrets.showing() == nullptr);
        }
    }
}

// Grok and Muse from a window on another machine than the server (an iPhone, an Android tablet, a window over the
// tailnet): the offer carries the vendor's device page beside the private page on the server's loopback; the window
// opens the vendor's page with no gate and no forward, says the code to enter there, and asks for nothing.
void devicePageFromAnotherMachine() {
    for (const auto& [provider, page, code, name] :
         std::vector<std::tuple<std::string, std::string, std::string, std::string>>{
             {"grok", "https://accounts.x.ai/device?user_code=FXHO-0001", "FXHO-0001", "Grok"},
             {"muse", "https://auth.meta.com/oauth/device/?user_code=WXHO-7890", "WXHO-7890", "Muse"},
             {"codex", "https://auth.openai.com/codex/device?user_code=QXHO-4JK2N", "QXHO-4JK2N", "Codex"}}) {
        Fixture f("studio.local", "iphone");
        std::pair<sync::SessionId, std::string> tab{9, provider + "-main"};
        f.signIn.activeTab = [&] { return tab; };
        f.signIn.claimSessions[tab.second] = tab.first;
        LinkSecrets secrets;
        secrets.port = &f.port;
        secrets.signIn = &f.signIn;
        const std::string portal = "http://127.0.0.1:5000/nexus-signin/" + std::string(64, 'b');
        sync::Sessions state = offering("tokWindowA1", portal, "studio", provider);
        auto offers = state.offers();
        offers.front().pasteUrl = sync::SecretValue(page);
        state.setOffers(offers);
        f.signIn.choose(provider + "-main");
        f.signIn.received(state);
        f.signIn.step();
        CHECK(f.opened.size() == 1 && f.opened.front() == page && f.gates.empty());
        CHECK(f.port.sent.size() == 1 && f.port.sent.back().kind == sync::ActionKind::SignInOpened);
        CHECK(secrets.showing() == nullptr);
        CHECK(f.signIn.problem.find(code) != std::string::npos && f.signIn.problem.find(name) != std::string::npos);
        // Clicking the account again opens the same page, never the private page.
        f.signIn.problem.clear();
        const std::string said = f.signIn.reopen(f.signIn.opener.view().front());
        CHECK(f.opened.size() == 2 && f.opened.back() == page && said.find(code) != std::string::npos);
    }
}

// What a claim says of its window (Action::offMachine, LinkSignIn::offMachine): a window whose browser cannot reach the
// server's loopback says it is off the machine, so a Codex flow it starts is Codex's device flow; a window on the
// server's machine, or one with a forward to it, keeps Codex's browser flow (f484b8b8).
void claimSaysOffMachine() {
    for (const bool loopback : {false, true}) {
        Fixture f(loopback ? "studio" : "localhost", "studio");
        f.signIn.loopback = loopback;
        f.signIn.opener.showAccount("codex-main");
        f.signIn.received(offering("", "", "studio", "codex"));
        f.signIn.step();
        CHECK(f.port.sent.size() == 1 && f.port.sent.back().kind == sync::ActionKind::SignInClaim);
        CHECK(!f.port.sent.empty() && f.port.sent.back().offMachine == !loopback);
    }
    // A forward to the server reaches its loopback: not off the machine, for Codex; Grok's page never needs one.
    Fixture forwarded("localhost", "studio");
    forwarded.signIn.forwardPage = [](const std::string&, std::uint16_t, bool, std::function<void()>) {
        return std::unique_ptr<SignInForward>();
    };
    CHECK(!forwarded.signIn.offMachine("codex") && forwarded.signIn.offMachine("grok") &&
          !forwarded.signIn.offMachine("claude"));
}

void cancelsOwnedEnrollmentBeforeUrl() {
    for (const auto* provider : {"claude", "codex", "antigravity", "grok", "muse"}) {
        for (const bool supported : {false, true}) for (const bool owned : {false, true}) {
            Fixture f("studio.local", "laptop");
            auto state = offering(owned ? "tokWindowA1" : "another-window", "", "studio", provider);
            auto offers = state.offers();
            offers.front().cancelSupported = supported;
            state.setOffers(offers);
            f.signIn.received(state);
            f.signIn.choose(std::string(provider) + "-main");
            CHECK(f.port.sent.empty());
            f.signIn.choose("replacement");
            CHECK(f.opened.empty());
            if (supported && owned) {
                CHECK(f.port.sent.size() == 1);
                if (!f.port.sent.empty()) {
                    const auto& action = f.port.sent.front();
                    CHECK(action.kind == sync::ActionKind::SignInCancel && action.request == 3);
                    CHECK(action.text == "tokWindowA1" && action.secret.empty());
                }
            } else CHECK(f.port.sent.empty());
        }
    }
}

void claimsOnceShown() {
    Fixture f("studio.local", "studio");
    f.signIn.received(offering("", "", "studio"));
    f.signIn.step();
    CHECK(f.port.sent.empty());     // not shown: it claims nothing
    f.signIn.shown();
    f.signIn.step();
    CHECK(f.port.sent.size() == 1);
    CHECK(f.port.sent[0].kind == sync::ActionKind::SignInClaim);
    CHECK(f.port.sent[0].request == 3);
    CHECK(f.port.sent[0].text == "tokWindowA1");
    f.signIn.step();
    CHECK(f.port.sent.size() == 1); // once
}

void opensOnOneMachine() {
    Fixture f("localhost", "laptop");
    f.signIn.received(offering("tokWindowA1", kUrl, "laptop"));
    f.signIn.step();
    CHECK(f.opened.size() == 1 && f.opened[0] == kUrl);
    CHECK(f.gates.empty());         // Claude Code's own listener takes the redirect
    CHECK(f.port.sent.size() == 1);
    CHECK(f.port.sent[0].kind == sync::ActionKind::SignInOpened);
    CHECK(f.port.sent[0].request == 3);
    CHECK(f.port.sent[0].text.find("54545") == std::string::npos);   // the action carries no URL
    f.signIn.step();
    CHECK(f.opened.size() == 1);    // once
}

void gatesAcrossMachines() {
    Fixture f("studio.local", "laptop");
    f.signIn.received(offering("tokWindowA1", kUrl, "studio"));
    f.signIn.step();
    CHECK(f.gates.size() == 1);
    CHECK(f.gates[0].port == 54545 && f.gates[0].path == "/callback" && f.gates[0].state == "fakeStHostXq7wP2");
    CHECK(f.opened.size() == 1);
    CHECK(f.port.sent.size() == 1 && f.port.sent[0].kind == sync::ActionKind::SignInOpened);
}

void leavesAnotherWindowsFlow() {
    Fixture f("studio.local", "laptop");
    f.signIn.shown();
    f.signIn.received(offering(sync::kSignInHeldBy, "", "studio"));
    f.signIn.step();
    CHECK(f.port.sent.empty());
    CHECK(f.opened.empty());
}

void lostForgetsTheView() {
    Fixture f("studio.local", "laptop");
    f.signIn.received(offering("", "", "studio"));
    f.signIn.lost();
    f.signIn.shown();
    f.signIn.step();
    CHECK(f.port.sent.empty());
}

// A URL to a host not on Claude's list: the window opens nothing, binds no gate, sends nothing up, and says so in a
// plain line that holds none of the URL.
void refusesALookalike() {
    Fixture f("studio.local", "laptop");
    const std::string lookalike = "https://claude.com.evil.example/cai/oauth/authorize?redirect_uri=http%3A%2F%2F"
                                  "localhost%3A54545%2Fcallback&state=fakeStHostXq7wP2";
    f.signIn.received(offering("tokWindowA1", lookalike, "studio"));
    f.signIn.step();
    CHECK(f.opened.empty() && f.gates.empty() && f.port.sent.empty());
    CHECK(f.signIn.problem.find("sign-in address failed validation") != std::string::npos);
    CHECK(f.signIn.problem.find("evil") == std::string::npos && f.signIn.problem.find("fakeSt") == std::string::npos);
    f.signIn.problem.clear();
    f.signIn.step();
    CHECK(f.signIn.problem.empty() && f.opened.empty());    // once
}

// The refusal is said in the profile's words (ui_text sign_in_bad_address, as a reopen of the same offer says it), never
// C++'s own sentence. Plant: step() words it "<account>'s sign-in address failed validation. Restart ...".
void refusalSaysThePolicysSentence() {
    Fixture f("studio.local", "laptop");
    UiText words;
    words.sign_in_bad_address = "That sign-in address is not one nexus opens (fixture).";
    f.signIn.words = &words;
    const std::string lookalike = "https://claude.com.evil.example/cai/oauth/authorize?redirect_uri=http%3A%2F%2F"
                                  "localhost%3A54545%2Fcallback&state=fakeStHostXq7wP2";
    f.signIn.received(offering("tokWindowA1", lookalike, "studio"));
    f.signIn.step();
    CHECK(f.opened.empty() && f.signIn.problem == "That sign-in address is not one nexus opens (fixture).");
    Fixture g("studio.local", "studio");
    g.signIn.words = &words;
    words.sign_in_locked = "Locked here";
    words.sign_in_other_tab = "Other tab";
    words.sign_in_other_window = "Other window";
    words.sign_in_opening = "In progress";
    words.sign_in_callback_gone = "Page closed";
    sync::SignInOffer offer;
    offer.id = 3;
    offer.account = "claude-main";
    offer.provider = "claude";
    offer.opener = "tokWindowA1";
    CHECK(g.signIn.reopen(offer) == "In progress");
    offer.opener = "other";
    CHECK(g.signIn.reopen(offer) == "Other window");
    g.signIn.claimSessions[offer.account] = 9;
    CHECK(g.signIn.reopen(offer) == "Other tab");
    g.signIn.lock();
    CHECK(g.signIn.reopen(offer) == "Locked here");
    Fixture remote("studio.local", "laptop");
    remote.signIn.words = &words;
    remote.signIn.received(offering("tokWindowA1", kUrl, "laptop"));
    remote.signIn.step();
    offer.opener = "tokWindowA1";
    offer.host = "studio";
    offer.url = sync::SecretValue(kUrl);
    CHECK(remote.signIn.reopen(offer) == "Page closed");
}

void deliberateSwitchOnly() {
    Fixture f("studio", "laptop");
    f.signIn.received(offering("tokWindowA1", kUrl, "studio"));
    f.signIn.step();
    const auto sent = f.port.sent.size();
    f.signIn.choose("claude-main");
    CHECK(f.signIn.opener.gate() == 3 && f.port.sent.size() == sent);
    f.signIn.lock();
    f.signIn.choose("another");
    CHECK(f.signIn.opener.gate() == 3 && f.port.sent.size() == sent);
    f.signIn.unlock();
    f.signIn.choose("another");
    CHECK(!f.signIn.opener.gate() && f.port.sent.size() == sent + 1);
    const auto& cancel = f.port.sent.back();
    CHECK(cancel.kind == sync::ActionKind::SignInCallback && cancel.request == 3);
    sync::SignInDesk desk;
    desk.need(3, "claude-main", "claude");
    desk.claim(3, "tokWindowA1", 0);
    desk.url("claude-main", 3, sync::SecretValue(kUrl));
    desk.opened(3, "tokWindowA1");
    CHECK(desk.callback(3, cancel.text, cancel.secret).replays.size() == 1);
    CHECK(desk.callback(3, cancel.text, cancel.secret).replays.empty());
    desk.exited("claude-main", 3, "declined");
    CHECK(desk.stateOf(3) == sync::SignInState::Cancelled);
    f.signIn.choose("third");
    CHECK(f.port.sent.size() == sent + 1);
}

void pastedCodeAnywhere() {
    const std::string google = "https://accounts.google.com/o/oauth2/auth?client_id=fake-client&state=fakeStHostXq7wP2";
    const std::string code = "4/0AfakeHostCodeQx7wP2mZ";
    Fixture f("studio.local", "ipad");
    std::pair<sync::SessionId, std::string> tab{9, "antigravity-main"};
    f.signIn.forwardPage = [](auto&&...) -> std::unique_ptr<SignInForward> { CHECK(false); return {}; };
    f.signIn.activeTab = [&] { return tab; };
    UiText words;
    words.sign_in_code_name = "Confirmation";
    words.sign_in_code_hint = "Enter the code";
    LinkSecrets secrets;
    secrets.words = &words;
    secrets.port = &f.port;
    secrets.signIn = &f.signIn;
    f.signIn.opener.showAccount("antigravity-main");
    f.signIn.received(offering("", "", "studio", "antigravity"));
    f.signIn.step();
    CHECK(f.port.sent.size() == 1 && f.port.sent.back().kind == sync::ActionKind::SignInClaim && f.port.sent.back().pastesCode);
    f.signIn.received(offering("tokWindowA1", google, "studio", "antigravity"));
    f.signIn.step();
    CHECK(f.opened.size() == 1 && f.opened.front() == google && f.gates.empty());
    CHECK(f.port.sent.size() == 2 && f.port.sent.back().kind == sync::ActionKind::SignInOpened);
    // No code wanted yet: no ask.
    CHECK(secrets.showing() == nullptr && f.signIn.codeAsk() == nullptr);
    f.signIn.received(offering("tokWindowA1", google, "studio", "antigravity", true));
    // Another tab's account: no ask there.
    f.signIn.claimSessions[tab.second] = tab.first;
    tab = {4, "antigravity-main"};
    CHECK(secrets.showing() == nullptr);
    tab = {4, "claude-main"};
    CHECK(secrets.showing() == nullptr);
    tab = {9, "antigravity-main"};
    const SecretAsk* ask = secrets.showing();
    CHECK(ask != nullptr && (ask->id & LinkSecrets::kCodeAsk) != 0 && ask->what == "Confirmation" &&
          ask->why == "Enter the code" && ask->account == "antigravity-main");
    if (ask == nullptr) return;
    // Escape puts it away; Sign in in the tab asks again; what was typed is wiped.
    secrets.type("partial");
    secrets.cancel();
    CHECK(secrets.showing() == nullptr && f.signIn.typedCode().empty() && f.port.sent.size() == 2);
    f.signIn.askCodeAgain(3);
    CHECK(secrets.showing() != nullptr && secrets.typed().empty());
    // Pasted with the line break and spaces a paste brings: sent trimmed, once, and the field wiped.
    secrets.type("  " + code + "\r\n");
    CHECK(secrets.typed() == "  " + code + "\r\n");
    secrets.submit();
    CHECK(f.port.sent.size() == 3);
    const sync::Action& sent = f.port.sent.back();
    CHECK(sent.kind == sync::ActionKind::SignInCode && sent.request == 3 && sent.text == "tokWindowA1" &&
          sent.session == 9 && sent.secret.bytes() == code);
    CHECK(f.signIn.typedCode().empty() && secrets.showing() == nullptr);
    // The flow still says a code is wanted (the server has not answered yet): this window sends no second.
    secrets.submit();
    CHECK(f.port.sent.size() == 3 && secrets.showing() == nullptr && sent.account == "antigravity-main");
    CHECK(f.port.sent.front().pastesCode);      // its claim says it takes a pasted code
    // A state from before the server applied it (action 3 not yet acknowledged) still wanting a code: no ask.
    sync::Sessions pending = offering("tokWindowA1", google, "studio", "antigravity", true);
    pending.setNextAction(3);
    f.signIn.received(pending);
    CHECK(secrets.showing() == nullptr && f.signIn.codeSent(3));
    // The server applied it and the flow still wants a code: it was refused (the refusal's line is in the tab), and
    // the ask opens again, so the person can paste the right one.
    sync::Sessions refused = offering("tokWindowA1", google, "studio", "antigravity", true);
    refused.setNextAction(4);
    f.signIn.received(refused);
    CHECK(!f.signIn.codeSent(3) && secrets.showing() != nullptr);
    // A paste that is no code (two words, a line break inside) is never sent; the window says why, the ask stays.
    secrets.type("Paste this code\ninto your application");
    secrets.submit();
    CHECK(f.port.sent.size() == 3 && f.signIn.typedCode().empty() && secrets.showing() != nullptr);
    CHECK(f.signIn.problem.find("not a sign-in code") != std::string::npos);
    f.signIn.problem.clear();
    // Copied with its quote marks (curly, as a page or a chat brings them) and a line break: sent without them.
    const std::string quoted = "4/0A" + std::string(71, 'x');
    secrets.type(" \xe2\x80\x9c" + quoted + "\xe2\x80\x9d\n");
    secrets.submit();
    CHECK(f.port.sent.size() == 4 && f.port.sent.back().secret.bytes() == quoted && f.signIn.codeSent(3));
    // Taken: the state that acknowledges it no longer wants a code, and nothing asks again.
    sync::Sessions taken = offering("tokWindowA1", google, "studio", "antigravity", false);
    taken.setNextAction(5);
    f.signIn.received(taken);
    CHECK(f.signIn.codeSent(3) && secrets.showing() == nullptr);
    // A server that reports nothing applied (nextAction 0): a code sent stays sent.
    Fixture silent("studio.local", "ipad");
    silent.signIn.activeTab = [&] { return tab; };
    silent.signIn.opener.showAccount("antigravity-main");
    silent.signIn.received(offering("tokWindowA1", google, "studio", "antigravity", true));
    silent.signIn.step();
    silent.signIn.typeCode(code);
    silent.signIn.submitCode();
    silent.signIn.received(offering("tokWindowA1", google, "studio", "antigravity", true));
    CHECK(silent.port.sent.size() == 2 && silent.signIn.codeSent(3) && silent.signIn.codeAsk() == nullptr);
    // A flow another window holds never asks here.
    Fixture other("studio.local", "laptop");
    other.signIn.activeTab = [&] { return tab; };
    other.signIn.opener.showAccount("antigravity-main");
    other.signIn.received(offering(sync::kSignInHeldBy, "", "studio", "antigravity", true));
    other.signIn.step();
    CHECK(other.signIn.codeAsk() == nullptr && other.port.sent.empty());
    // Its link lost: the field is wiped.
    Fixture lost("studio.local", "ipad");
    lost.signIn.activeTab = [&] { return tab; };
    lost.signIn.opener.showAccount("antigravity-main");
    lost.signIn.received(offering("tokWindowA1", google, "studio", "antigravity", true));
    lost.signIn.step();
    lost.signIn.typeCode(code);
    CHECK(lost.signIn.typedCode().bytes() == code);
    lost.signIn.lost();
    CHECK(lost.signIn.typedCode().empty() && lost.signIn.codeAsk() == nullptr);
    // The desk never replays a callback for it.
    sync::SignInDesk desk;
    desk.need(1, "antigravity-main", "antigravity");
    desk.claim(1, "w1", 1000);
    CHECK(desk.url("antigravity-main", 1, sync::SecretValue(google)).changed);
    CHECK(desk.opened(1, "w1").changed);
    CHECK(desk.callback(1, "w1", sync::SecretValue("code=dummy&state=fakeStHostXq7wP2")).replays.empty());
}

void unrelatedSessionCannotCancelEnrollment() {
    Fixture f("studio", "macbook");
    const std::string account = "antigravity-main";
    f.signIn.claimSessions[account] = 10;
    f.signIn.activeTab = [] { return std::pair<sync::SessionId, std::string>{11, "other"}; };
    auto state = offering("tokWindowA1", "", "studio", "antigravity");
    auto offers = state.offers();
    offers.front().cancelSupported = true;
    state.setOffers(offers);
    f.signIn.received(state);
    f.signIn.choose("other");
    CHECK(f.port.sent.empty());
    CHECK(!f.signIn.reopen(offers.front()).empty() && f.opened.empty());
}

void privateSignInPages() {
    const std::string nonce(64, 'a');
    const std::string path = "/nexus-signin/" + nonce;
    const std::string url = "http://127.0.0.1:54321" + path;
    for (const char* provider : {"codex", "grok", "muse"}) {
        CHECK(sync::hasSignIn(provider));
        Fixture f("tester@studio-alias", "studio");
        f.signIn.loopback = true;
        f.signIn.shown();
        f.signIn.received(offering("", "", "studio", provider));
        f.signIn.step();
        CHECK(f.port.sent.empty()); // Showing the overlay never opens an unrelated private provider page.
        f.signIn.opener.showAccount(std::string(provider) + "-main");
        f.signIn.step();
        CHECK(f.port.sent.size() == 1 && f.port.sent.back().kind == sync::ActionKind::SignInClaim);
        f.signIn.received(offering("tokWindowA1", url, "studio", provider));
        f.signIn.step();
        f.signIn.step();
        CHECK(f.opened.size() == 1 && f.opened.front() == url && f.gates.empty());
        CHECK(f.port.sent.size() == 2 && f.port.sent.back().kind == sync::ActionKind::SignInOpened);
        CHECK(f.port.sent.back().text == "tokWindowA1" && f.port.sent.back().secret.empty());

        // Even an already-claimed offer bearing the window's own hostname cannot open a page on another machine.
        // Grok and Muse claim from anywhere (their vendor's device page, devicePageFromAnotherMachine); with only the
        // private page offered they wait for that page, unopened, and say so once.
        const bool device = sync::signsInOnDevicePage(provider);
        Fixture remote("localhost", "studio");   // an SSH alias whose actual endpoint is remote
        remote.signIn.opener.showAccount(std::string(provider) + "-main");
        remote.signIn.received(offering("", "", "studio", provider));
        remote.signIn.step();
        CHECK(remote.signIn.opener.armed() == !device);
        CHECK(remote.port.sent.size() == (device ? 1u : 0u));
        remote.port.sent.clear();
        remote.signIn.received(offering("tokWindowA1", url, "studio", provider));
        remote.signIn.step();
        CHECK(remote.port.sent.empty() && remote.opened.empty() && remote.gates.empty());
        CHECK(device == (remote.signIn.problem.find("Waiting for the ") == 0));
        remote.signIn.problem.clear();
        remote.signIn.step();
        CHECK(remote.signIn.problem.empty() && remote.opened.empty());

        if (std::string_view(provider) == "codex" || std::string_view(provider) == "antigravity") {
            struct Forward : SignInForward {
                State state = State::Starting;
                State poll() override { return state; }
            };
            Forward* tunnel = nullptr;
            remote.signIn.forwardPage = [&](const std::string& host, std::uint16_t port, bool codexCallback, std::function<void()>) {
                CHECK(codexCallback == (std::string_view(provider) == "codex"));
                CHECK(host == "localhost" && port == 54321);
                auto result = std::make_unique<Forward>();
                tunnel = result.get();
                return result;
            };
            remote.signIn.step();
            CHECK(tunnel && remote.opened.empty() && remote.port.sent.empty());
            if (tunnel) tunnel->state = SignInForward::State::Failed;
            remote.signIn.step();
            CHECK(!remote.signIn.problem.empty() && remote.opened.empty() && remote.port.sent.empty());
            remote.signIn.problem.clear();
            const auto offer = remote.signIn.opener.view().front();
            CHECK(remote.signIn.reopen(offer).empty());
            if (tunnel) tunnel->state = SignInForward::State::Ready;
            remote.signIn.step();
            CHECK(remote.opened.size() == 1 && remote.opened.front() == url);
            CHECK(remote.port.sent.size() == 1 && remote.port.sent.back().kind == sync::ActionKind::SignInOpened);
            remote.signIn.step();
            CHECK(remote.opened.size() == 1);
            CHECK(remote.signIn.reopen(offer).empty() && remote.opened.size() == 2);
            CHECK(remote.port.sent.size() == 1);
            remote.signIn.lost();
        }

        sync::SignInDesk desk;
        desk.need(1, "test-account", provider);
        desk.claim(1, "w1", 1000);
        CHECK(desk.url("test-account", 1, sync::SecretValue(url)).changed);
        CHECK(desk.opened(1, "w1").changed);
        CHECK(desk.callback(1, "w1", sync::SecretValue("code=dummy")).replays.empty());
        CHECK(desk.stateOf(1) == sync::SignInState::Waiting);
    }
    sync::SignInTarget target;
    CHECK(sync::parseSignInUrl("claude", kUrl, &target));
    CHECK(sync::parseSignInUrl("codex", url, &target) && target.port == 54321 && target.state.empty());
    CHECK(!sync::parseSignInUrl("claude", url, &target));
    CHECK(!sync::hasSignIn("unknown") && !sync::parseSignInUrl("unknown", url, &target));
    for (const std::string& bad : {
            kUrl, "http://localhost:54321" + path, "http://127.0.0.1.example:54321" + path,
            "http://127.0.0.1:05432" + path, "http://127.0.0.1:22" + path, "http://127.0.0.1:65536" + path,
            "http://127.0.0.1:54321/" + nonce, url + "#", url + "?code=0", url + "/", url.substr(0, url.size() - 1),
            url.substr(0, url.size() - 1) + "A"}) {
        CHECK(!sync::parseSignInUrl("muse", bad, &target));
    }
}

// The client lock (window_lock.h): locking takes back the claim a show allowed, and while locked no step claims, opens
// or sends anything; unlocking alone allows nothing until the owner's next show.
void lockedClaimsNothing() {
    Fixture f("studio.local", "studio");
    f.signIn.received(offering("", "", "studio"));
    f.signIn.shown();
    f.signIn.lock();
    f.signIn.step();
    CHECK(f.port.sent.empty());
    f.signIn.unlock();
    f.signIn.step();
    CHECK(f.port.sent.empty());     // the show before the lock allows nothing after it
    f.signIn.shown();
    f.signIn.lock();                // shown while locked (the overlay's lock screen): still nothing
    f.signIn.step();
    CHECK(f.port.sent.empty());
    f.signIn.unlock();
    f.signIn.shown();
    f.signIn.step();
    CHECK(f.port.sent.size() == 1 && f.port.sent[0].kind == sync::ActionKind::SignInClaim);
    // An offer this window holds is not opened while locked.
    Fixture g("localhost", "laptop");
    g.signIn.received(offering("tokWindowA1", kUrl, "laptop"));
    g.signIn.lock();
    g.signIn.step();
    CHECK(g.opened.empty() && g.port.sent.empty());
    g.signIn.unlock();
    g.signIn.step();
    CHECK(g.opened.size() == 1);
}

} // namespace

// A code sent that did not finish its sign-in is told with the harness's own name and the page a click opens fresh:
// Claude's for Claude, Google's for Antigravity (a Google account's login), the harness's own for any other; never
// "Antigravity" or "Google" for another harness. Plant: every provider but claude worded as Antigravity's.
void codeNotTakenNamesItsHarness() {
    CHECK(nexus::LinkSignIn::codeNotTakenNotice("claude") ==
          "Claude did not complete sign-in after you submitted the code. Click your account to open a fresh Claude "
          "sign-in page.");
    CHECK(nexus::LinkSignIn::codeNotTakenNotice("antigravity") ==
          "Antigravity did not complete sign-in after you submitted the code. Click your account to open a fresh "
          "Google sign-in page.");
    for (const std::string provider : {"codex", "grok", "muse", "mock"}) {
        const std::string said = nexus::LinkSignIn::codeNotTakenNotice(provider);
        const std::string name = nexus::LinkSignIn::providerName(provider);
        CHECK(said.find("Antigravity") == std::string::npos && said.find("Google") == std::string::npos);
        CHECK(said.rfind(name + " did not complete sign-in", 0) == 0);
        CHECK(said.find("a fresh " + name + " sign-in page.") != std::string::npos);
    }
}

int main() {
    cancelsOwnedEnrollmentBeforeUrl();
    claimsOnceShown();
    lockedClaimsNothing();
    opensOnOneMachine();
    gatesAcrossMachines();
    leavesAnotherWindowsFlow();
    lostForgetsTheView();
    refusesALookalike();
    pastedCodeAnywhere();
    claudePasteFromAnotherMachine();
    devicePageFromAnotherMachine();
    claimSaysOffMachine();
    unrelatedSessionCannotCancelEnrollment();
    privateSignInPages();
    deliberateSwitchOnly();
    codeNotTakenNamesItsHarness();
    refusalSaysThePolicysSentence();
    if (failures != 0) {
        std::fprintf(stderr, "signin host: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("signin host: ok\n");
    return 0;
}
