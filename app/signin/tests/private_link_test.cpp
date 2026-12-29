// The channel secrets and sign-ins ride on (private_link.h), both real ends: the exchange, what each end does with
// bytes it should not get, a link that takes no writes, and that no value is ever in the bytes on the way or left in
// memory that was freed. No time, no sockets.
//
// The memory check replaces this program's operator delete: every block is searched for the made-up values as it is
// freed. A block freed with one in it, on purpose, shows the search finds it.

#include "one_frame_transport.h"
#include "private_link.h"
#include "secrets.h"
#include "signin_hub.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#if defined(__APPLE__)
#include <malloc/malloc.h>
#elif defined(_WIN32)
#include <malloc.h>
#else
#include <malloc.h>
#endif

#if defined(__clang__) || defined(__GNUC__)
#define READS_FREED_BLOCKS __attribute__((no_sanitize("address"), noinline))
#else
#define READS_FREED_BLOCKS
#endif

namespace {

// Made up, and long enough that no other bytes hold them by chance. Never copied into a string of the test's own.
constexpr char kValue[] = "fakeQm8vTrXwPq5LnZk3HdYs7Jb2";
constexpr char kSecretUrlState[] = "fakeStPw3kGdHbX5rT8yU2iO4mN7";
constexpr char kUrl[] =
    "https://claude.com/cai/oauth/authorize?redirect_uri=http%3A%2F%2Flocalhost%3A54545%2Fcallback"
    "&state=fakeStPw3kGdHbX5rT8yU2iO4mN7";

bool watching = false;
std::size_t left_behind = 0;

// Any 12 bytes in a row of either value: a piece left behind counts too.
READS_FREED_BLOCKS bool holds_value(const unsigned char* p, std::size_t n) {
    constexpr std::size_t kRun = 12;
    for (std::size_t i = 0; i + kRun <= n; ++i) {
        for (const char* v : {kValue, kSecretUrlState}) {
            for (std::size_t at = 0; at + kRun < sizeof kValue; at += 4) {
                std::size_t k = 0;
                while (k < kRun && p[i + k] == static_cast<unsigned char>(v[at + k])) ++k;
                if (k == kRun) return true;
            }
        }
    }
    return false;
}

std::size_t block_size(void* p) {
#if defined(__APPLE__)
    return malloc_size(p);
#elif defined(_WIN32)
    return _msize(p);
#else
    return malloc_usable_size(p);
#endif
}

void freed(void* p) {
    if (p == nullptr) return;
    if (watching && holds_value(static_cast<const unsigned char*>(p), block_size(p))) ++left_behind;
    std::free(p);
}

}  // namespace

void* operator new(std::size_t n) {
    // Zeroed, so that what an earlier block held is never read as this one's.
    if (void* p = std::calloc(1, n == 0 ? 1 : n)) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t n) { return ::operator new(n); }
void operator delete(void* p) noexcept { freed(p); }
void operator delete[](void* p) noexcept { freed(p); }
void operator delete(void* p, std::size_t) noexcept { freed(p); }
void operator delete[](void* p, std::size_t) noexcept { freed(p); }

namespace {

using namespace nexus::app::signin;
using nexus::app::signin::test::OneFrameLink;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

bool same(const SecretValue& v, std::string_view want) { return std::string_view(v.bytes()) == want; }

struct Pair {
    OneFrameLink link;
    std::unique_ptr<PrivateWindow> window;
    std::unique_ptr<PrivateServer> server;
    PrivateState show;
    std::vector<std::string> gone;
    std::vector<std::uint64_t> acted;
    std::vector<std::string> actors;
    std::string refuse;     // what the server answers

    Pair() {
        window = std::make_unique<PrivateWindow>(link.window);
        serve();
    }
    ~Pair() { server.reset(); }     // while what its end tells is still here
    void serve() {
        server.reset();
        PrivateServer::Hooks h;
        h.state = [this](const std::string& w) {
            PrivateState s = show;
            s.self = w;
            return s;
        };
        h.act = [this](const std::string& w, const PrivateAction& a) {
            acted.push_back(a.request);
            actors.push_back(w);
            return refuse;
        };
        h.gone = [this](const std::string& w) { gone.push_back(w); };
        server = std::make_unique<PrivateServer>(link.server, std::move(h));
    }
    // Runs both ends until neither has anything to say.
    void settle() {
        for (int i = 0; i < 64; ++i) {
            OneFrameLink::let_all(link.up);
            server->beat();
            server->tick();
            OneFrameLink::let_all(link.down);
            window->tick();
            if (link.up.sent.empty() && link.down.sent.empty() && !server->waits_for_beat()) return;
        }
        const bool the_two_ends_fell_quiet = false;
        CHECK(the_two_ends_fell_quiet);
    }
};

PrivateAction act(PrivateActionKind kind, std::uint64_t request) {
    PrivateAction a;
    a.kind = kind;
    a.request = request;
    return a;
}

void exchange() {
    Pair p;
    CHECK(!p.window->linked() && !p.server->linked());
    p.settle();
    CHECK(p.window->linked() && p.server->linked());
    // The window learns its token from the server, and it is a claim token of the server's making.
    const std::string first = p.server->window();
    CHECK(p.window->state().self == first && isClaimToken(first) && first.size() == 32);
    // An action, its answer once, and the answer's code.
    const std::uint64_t n = p.window->send(act(PrivateActionKind::SecretCancel, 7));
    CHECK(!p.window->take_answer(n));
    p.settle();
    CHECK(p.acted == std::vector<std::uint64_t>{7} && p.actors[0] == first);
    CHECK(p.window->take_answer(n) == std::optional<std::string>("") && !p.window->take_answer(n));
    p.refuse = code_refusal::kNotACode;
    const std::uint64_t m = p.window->send(act(PrivateActionKind::SignInCode, 8));
    p.settle();
    CHECK(p.window->take_answer(m) == std::optional<std::string>(code_refusal::kNotACode));
    // A changed state reaches the window whole.
    p.show.requests.push_back(SecretRequest{4, "a1", "oauth-token", 1, "f", "why", ""});
    const std::uint64_t before = p.window->revision();
    p.settle();
    CHECK(p.window->revision() == before);      // nothing is sent until the server says it changed
    p.server->changed();
    p.settle();
    CHECK(p.window->revision() == before + 1 && p.window->state().requests == p.show.requests);
    CHECK(p.gone.empty());
}

void new_server() {
    Pair p;
    p.settle();
    const std::string first = p.server->window();
    // A new server under the same window: it greets, and the window is a new one to it.
    p.serve();
    CHECK(p.gone == std::vector<std::string>{first});
    p.settle();
    CHECK(p.window->linked() && p.server->linked() && p.server->window() != first);
    // An action on its way to a server that went: a secret's goes again, a sign-in's is answered link-lost.
    const std::uint64_t secret = p.window->send(act(PrivateActionKind::SecretCancel, 1));
    const std::uint64_t flow = p.window->send(act(PrivateActionKind::SignInOpened, 2));
    p.serve();
    p.settle();
    CHECK(p.acted == std::vector<std::uint64_t>{1});
    CHECK(p.window->take_answer(secret) == std::optional<std::string>(""));
    CHECK(p.window->take_answer(flow) == std::optional<std::string>(kLinkLost));
    // The link itself ends with an answer owed.
    const std::uint64_t again = p.window->send(act(PrivateActionKind::SecretCancel, 3));
    p.server.reset();
    p.link.cut();
    p.window->lost();
    CHECK(!p.window->linked() && p.window->state().self.empty());
    p.serve();
    p.settle();
    CHECK(p.acted.back() == 3 && p.window->take_answer(again) == std::optional<std::string>(""));
}

// Bytes that are not the other end's.
void hostile() {
    // A sealed frame changed on the way: nothing of it is used, and the ends begin again.
    Pair p;
    p.settle();
    p.window->send(act(PrivateActionKind::SecretCancel, 1));
    p.link.up.sent.front().back() ^= 1;
    p.settle();
    CHECK(p.server->refused_frames() == 1 && p.window->linked() && p.acted == std::vector<std::uint64_t>{1});
    // One sent twice: the second opens under no count, so it is never taken.
    p.acted.clear();
    p.window->send(act(PrivateActionKind::SignInOpened, 2));
    p.link.up.sent.push_back(p.link.up.sent.front());
    p.settle();
    CHECK(p.acted == std::vector<std::uint64_t>{2} && p.window->linked());
    // One end's frames given back to it, a type changed, no bytes of this channel's at all, a length past the bound.
    p.show.requests.push_back(SecretRequest{4, "a1", "oauth-token", 1, "f", "why", ""});
    p.server->changed();
    p.server->tick();
    p.link.up.sent.push_back(p.link.down.sent.back());
    p.settle();
    p.window->send(act(PrivateActionKind::SecretCancel, 5));
    p.link.up.sent.front()[4] = static_cast<std::uint8_t>(PrivateFrame::Keyed);
    p.settle();
    p.link.up.sent.push_back(std::vector<std::uint8_t>(100, 0x41));
    p.link.up.sent.push_back({'N', 'X', 'P', 'V', 5, 0xFF, 0xFF, 0xFF, 0x7F});
    p.link.down.sent.push_back(std::vector<std::uint8_t>(100, 0x41));
    p.settle();
    p.acted.clear();
    p.serve();      // whatever state that left, a new server's greeting puts both ends right
    p.settle();
    const std::uint64_t n = p.window->send(act(PrivateActionKind::SecretCancel, 6));
    p.settle();
    CHECK(p.window->linked() && p.window->take_answer(n) == std::optional<std::string>(""));
    // A name past its bound is answered at once and never sent: the server could not read it.
    PrivateAction big = act(PrivateActionKind::SignInClaim, 0);
    big.account = std::string(kPrivateNameBytes + 1, 'a');
    CHECK(p.window->take_answer(p.window->send(std::move(big))) == std::optional<std::string>(kTooLarge));
    CHECK(p.link.up.sent.empty());
}

// A link that takes no write now takes it later, in order, and a server makes no second state while one waits.
void slow_link() {
    Pair p;
    p.settle();
    p.link.down.refuse = true;
    for (std::uint64_t i = 1; i <= 50; ++i) {
        p.show.requests.assign(1, SecretRequest{i, "a1", "oauth-token", 1, "f", std::string(200, 'w'), ""});
        p.server->changed();
        p.server->tick();
    }
    p.link.down.refuse = false;
    std::size_t states = 0;
    for (int i = 0; i < 4; ++i) {
        p.server->tick();
        states += p.link.down.sent.size();
        OneFrameLink::let_all(p.link.down);
        p.window->tick();
    }
    CHECK(states == 2 && p.window->state().requests.at(0).id == 50);
}

// A window that sends without end, and one that never reads: each costs the server a bounded piece a tick, and only its
// own channel stops.
void flood() {
    std::vector<std::uint8_t> open{'N', 'X', 'P', 'V', static_cast<std::uint8_t>(PrivateFrame::Open), 17, 0, 0, 0};
    open.resize(open.size() + 17, 2);     // the version, and a nonce
    {
        Pair p;
        p.settle();
        const std::uint64_t before = p.server->keys_made();
        for (int i = 0; i < 5000; ++i) p.link.up.sent.push_back(open);
        OneFrameLink::let_all(p.link.up);
        for (int i = 0; i < 4; ++i) p.server->tick();
        CHECK(p.server->keys_made() - before <= 4);
    }
    {
        // Its link takes nothing: nothing is queued past the one frame it would not take, and nothing more is read.
        Pair p;
        p.settle();
        p.link.down.refuse = true;
        const std::uint64_t before = p.server->keys_made();
        for (int round = 0; round < 50; ++round) {
            for (int i = 0; i < 100; ++i) p.link.up.sent.push_back(open);
            OneFrameLink::let_all(p.link.up);
            p.server->tick();
        }
        CHECK(p.server->keys_made() - before <= 1);
        CHECK(p.link.up.open.size() - p.link.up.at > 4000 * open.size());
        const std::size_t all = p.link.down.all.size();
        p.link.down.refuse = false;
        p.server->tick();
        CHECK(p.link.down.all.size() - all < 4096);
        // What it sent is still a window's: a real one begun after it is served.
        p.link.cut();
        p.window->lost();
        p.serve();
        p.settle();
        CHECK(p.window->linked());
    }
    {
        // A body longer than any action is refused at its head, not gathered.
        Pair p;
        p.settle();
        const std::uint64_t before = p.server->refused_frames();
        const std::uint32_t n = kPrivateActionBytes + 1000;
        p.link.up.sent.push_back({'N', 'X', 'P', 'V', 5, static_cast<std::uint8_t>(n), static_cast<std::uint8_t>(n >> 8),
                                  static_cast<std::uint8_t>(n >> 16), 0});
        OneFrameLink::let_all(p.link.up);
        p.server->tick();
        CHECK(p.server->refused_frames() == before + 1);
    }
}

// The whole way of a value and of a sign-in's URL, through the hub: from the window's field to the keeper, and from the
// runner to the window that holds the flow. Neither is in the bytes on the way, nor left in memory when it is freed.
void nothing_left() {
    struct Check : SecretKeeper {
        int stored = 0;
        bool fail = true;
        Kept keep(const std::string&, const std::string&, const SecretValue& value, std::string* why) override {
            if (fail) {
                *why = "the disk is full";
                return Kept::Failed;
            }
            if (same(value, kValue)) ++stored;
            return Kept::Durable;
        }
    };
    watching = true;
    {
        OneFrameLink link;
        Check keeper;
        std::uint64_t now = 1000, id = 0;
        SignInHub::Env env;
        PrivateServer* end = nullptr;
        env.mint = [&](const std::string&, std::string*) { return std::optional<std::uint64_t>(++id); };
        env.accounts = [] { return std::vector<HubAccount>{{"a1", "claude", ""}, {"a2", "claude", ""}}; };
        env.linked = [](const std::string&, const std::string&) { return true; };
        env.session = [](SessionId) { return std::optional<HubSession>(HubSession{"f", "a2", false}); };
        env.takers = [] { return true; };
        env.changed = [&] { if (end != nullptr) end->changed(); };
        env.now_ms = [&] { return now; };
        SignInHub hub(std::move(env), &keeper);
        SignInHub::Runner runner;
        hub.set_runner(std::move(runner), "studio");
        PrivateServer::Hooks hooks;
        hooks.state = [&](const std::string& w) { return hub.state_for(w); };
        hooks.act = [&](const std::string& w, const PrivateAction& a) { return hub.act(w, a); };
        hooks.gone = [&](const std::string& w) { hub.window_gone(w); };
        PrivateServer server(link.server, std::move(hooks));
        end = &server;
        PrivateWindow window(link.window);
        SecretPrompt prompt;
        const auto settle = [&] {
            for (int i = 0; i < 16; ++i) {
                OneFrameLink::let_all(link.up);
                server.tick();
                OneFrameLink::let_all(link.down);
                window.tick();
            }
        };
        settle();
        CHECK(hub.ask_secret(SecretAsker{1, 1, "f"}, "a1", "oauth-token", "").empty());
        settle();
        CHECK(prompt.received(window.state().requests) && prompt.showing() != nullptr);
        prompt.type(kValue);
        PrivateAction answer = act(PrivateActionKind::SecretAnswer, 0);
        CHECK(prompt.submit(&answer.request, &answer.secret));
        window.send(std::move(answer));
        settle();
        // The disk is full: the server holds it, and writes it when it can.
        CHECK(keeper.stored == 0 && hub.secrets().holding().size() == 1 && window.unanswered() == 0);
        keeper.fail = false;
        now += kSecretRetryFirstMs;
        hub.tick();
        CHECK(keeper.stored == 1);

        hub.report_signed_in("a2", false);
        settle();
        PrivateAction claim = act(PrivateActionKind::SignInClaim, 0);
        claim.session = 1;
        claim.account = "a2";
        window.send(std::move(claim));
        settle();
        CHECK(window.state().offers.size() == 1);
        if (!window.state().offers.empty()) {
            hub.sign_in_url("a2", window.state().offers[0].id, SecretValue(kUrl));
            settle();
            CHECK(same(window.state().offers[0].url, kUrl));
        }
        window.lost();
        CHECK(window.state().offers.empty());
        hub.drop();
        for (const OneFrameLink::Way* w : {&link.up, &link.down}) {
            CHECK(!w->all.empty() && !holds_value(w->all.data(), w->all.size()));
        }
        end = nullptr;
    }
    CHECK(left_behind == 0);
    if (left_behind != 0) std::fprintf(stderr, "  %zu blocks were freed with a value in them\n", left_behind);
    // The search itself: a value freed as it was is found.
    left_behind = 0;
    { std::string careless(kValue); CHECK(careless.size() == sizeof kValue - 1); }
    CHECK(left_behind == 1);
    watching = false;
}

}  // namespace

// The vault's own pages: a value goes up and comes down, in its action's answer alone, and is left nowhere.
void vault_pages() {
    Pair p;
    p.settle();
    left_behind = 0;
    watching = true;
    {
        SecretValue stored;
        bool open = true;
        p.server.reset();
        PrivateServer::Hooks h;
        h.state = [&p](const std::string& w) { PrivateState s = p.show; s.self = w; return s; };
        h.act = [](const std::string&, const PrivateAction&) { return std::string("not the hub's"); };
        h.vault = [&](const std::string&, const PrivateAction& a, SecretValue& reply) -> std::string {
            if (!open) return "vault-failed";
            if (a.ai != "ada" || a.account != "a1" || a.session != 7) return act_refusal::kSessionChanged;
            if (a.kind == PrivateActionKind::VaultSet) stored = SecretValue(a.secret.bytes());
            else reply = a.kind == PrivateActionKind::VaultNames ? SecretValue("EXAMPLE_KEY\n") : SecretValue(stored.bytes());
            return {};
        };
        p.server = std::make_unique<PrivateServer>(p.link.server, std::move(h));
        p.settle();
        const auto page = [&](PrivateActionKind kind, const char* value = "") {
            PrivateAction a;
            a.kind = kind;
            a.session = 7;
            a.ai = "ada";
            a.account = "a1";
            a.name = kind == PrivateActionKind::VaultNames ? "" : "EXAMPLE_KEY";
            a.secret = SecretValue(value);
            return p.window->send(std::move(a));
        };
        SecretValue got;
        const std::uint64_t set = page(PrivateActionKind::VaultSet, kValue);
        p.settle();
        CHECK(p.window->take_answer(set, &got) == std::optional<std::string>("") && got.empty());
        const std::uint64_t names = page(PrivateActionKind::VaultNames);
        const std::uint64_t shown = page(PrivateActionKind::VaultShow);
        p.settle();
        CHECK(p.window->take_answer(names, &got) == std::optional<std::string>("") && got.bytes() == "EXAMPLE_KEY\n");
        CHECK(p.window->take_answer(shown, &got) == std::optional<std::string>("") && got.bytes() == kValue);
        got.clear();
        // Closed before its answer, and after it came: nobody is given it, and it is wiped.
        const std::uint64_t late = page(PrivateActionKind::VaultShow);
        p.window->forget(late);
        p.settle();
        CHECK(!p.window->take_answer(late, &got) && got.empty());
        const std::uint64_t held = page(PrivateActionKind::VaultShow);
        p.settle();
        p.window->forget(held);
        CHECK(!p.window->take_answer(held, &got) && got.empty());
        // Many at once: one a beat, in order, and what came after them waits its turn.
        std::vector<std::uint64_t> flood;
        for (int i = 0; i < 5; ++i) flood.push_back(page(PrivateActionKind::VaultShow));
        OneFrameLink::let_all(p.link.up);
        p.server->beat();
        for (int i = 0; i < 8; ++i) {
            OneFrameLink::let_all(p.link.up);
            p.server->tick();
            OneFrameLink::let_all(p.link.down);
            p.window->tick();
        }
        CHECK(p.window->take_answer(flood[0], &got) && p.window->unanswered() == 4);
        p.settle();
        for (int i = 1; i < 5; ++i) CHECK(p.window->take_answer(flood[static_cast<std::size_t>(i)], &got) == std::optional<std::string>(""));
        got.clear();
        // Refused: a code, and nothing with it.
        open = false;
        const std::uint64_t no = page(PrivateActionKind::VaultShow);
        p.settle();
        CHECK(p.window->take_answer(no, &got) == std::optional<std::string>("vault-failed") && got.empty());
        // The link ends with one under way: told so, and never sent again.
        const std::uint64_t cut = page(PrivateActionKind::VaultSet, kValue);
        p.link.cut();
        p.window->lost();
        CHECK(p.window->take_answer(cut, &got) == std::optional<std::string>(kLinkLost) && p.window->unanswered() == 0);
        p.server.reset();
    }
    watching = false;
    CHECK(left_behind == 0);
}

int main() {
    vault_pages();
    exchange();
    new_server();
    hostile();
    slow_link();
    flood();
    nothing_left();
    if (failures != 0) std::fprintf(stderr, "private_link_test: %d checks failed\n", failures);
    return failures == 0 ? 0 : 1;
}
