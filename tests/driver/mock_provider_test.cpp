// Unit tests of the Mock provider (docs/setup.md, "Testing without an AI account"): its driver's script
// (src/driver/scripted.h mockScript, mockFillIn), its sign-in page (src/server/mock_signin.h mockSignInPage), and its
// names (accounts/product_names.h). Pure: no files, processes, sockets or time. The driver's process is
// driver_fake_mock's (fake_driver_test.cpp); the whole path, setup to a reply, is setup_functional_mock's.

#include <cstdio>
#include <sstream>
#include <string>
#include <vector>

#include "accounts/product_names.h"
#include "driver/protocol.h"
#include "driver/scripted.h"
#include "server/mock_signin.h"
#include "sync/signin.h"

namespace {

using namespace nexus;
using namespace nexus::driver;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

// The script's blocks, by the line that starts each ("" for the lines before the first), each a list of its steps.
struct Block {
    std::string head;
    std::vector<std::string> steps;
};
std::vector<Block> blocks(const std::string& script) {
    std::vector<Block> out{{"", {}}};
    std::istringstream in(script);
    for (std::string line; std::getline(in, line);) {
        if (line.empty() || line[0] == '#') continue;
        if (line == "send" || line.starts_with("prompt ")) out.push_back({line, {}});
        else out.back().steps.push_back(line);
    }
    return out;
}

// What an `emit` step writes, given `turn` as a send block gives it.
std::optional<DriverMessage> emitted(const std::string& step, std::uint64_t turn) {
    std::string json = step.substr(5);
    if (turn != 0) json.insert(1, "\"turn\":" + std::to_string(turn) + ",");
    return decodeDriverMessage(json).message;
}

// The reply text of a `stream <ms> <json string>` step, as the Mock says it for `ai` and `prompt`.
std::string streamed(const std::string& step, const std::string& ai, const std::string& prompt) {
    const std::string json = step.substr(step.find(' ', 7) + 1);
    const auto d = decodeDriverMessage("{\"kind\":\"text\",\"turn\":1,\"delta\":" + json + "}");
    const Text* t = d.message ? std::get_if<Text>(&*d.message) : nullptr;
    return t ? mockFillIn(t->delta, ai, prompt) : std::string();
}

void script() {
    const std::vector<Block> b = blocks(mockScript());
    CHECK(b.size() == 3);
    if (b.size() != 3) return;
    // Start: the hello, as the Mock, with limit (a limited AI runs on it), and a subscription credential.
    CHECK(b[0].steps.size() == 3);
    CHECK(emitted(b[0].steps[0], 0) == DriverMessage(Hello{kProtocolVersion, "mock", {"limit"}}));
    CHECK(emitted(b[0].steps[1], 0) == DriverMessage(Credential{Billing::Subscription, "mock"}));
    CHECK(b[0].steps[2] == "option cycle");    // every prompt answered, however many
    // /mock out-of-credits: a usage limit, the out-of-credits state, then done with an error.
    CHECK(b[1].head == "prompt /mock out-of-credits" && b[1].steps.size() == 2);
    const auto limit = emitted(b[1].steps[0], 7);
    const Error* e = limit ? std::get_if<Error>(&*limit) : nullptr;
    CHECK(e != nullptr && e->code == ErrorCode::UsageLimit && e->turn == 7u && has(e->cause, "Mock"));
    CHECK(emitted(b[1].steps[1], 7) == DriverMessage(Done{7, Outcome::Error, std::nullopt, std::nullopt}));
    // Any other prompt: a pause, the reply streamed (so a stop lands in it), done ok.
    CHECK(b[2].head == "send" && b[2].steps.size() == 3);
    CHECK(b[2].steps[0].starts_with("pause "));
    CHECK(b[2].steps[1].starts_with("stream "));
    CHECK(emitted(b[2].steps[2], 3) == DriverMessage(Done{3, Outcome::Ok, std::nullopt, std::nullopt}));
    // The reply names the AI and its prompt first, so tests tell two Mock AIs apart, then markdown that wraps.
    const std::string ada = streamed(b[2].steps[1], "Ada", "hello there");
    CHECK(ada.starts_with("**Ada** (Mock) heard: hello there\n\n"));
    CHECK(has(ada, "\n## What this reply shows\n") && has(ada, "\n- ") && has(ada, "\n> ") && has(ada, "\n```\n"));
    CHECK(has(ada, "not a real AI"));
    CHECK(!has(ada, "{ai}") && !has(ada, "{prompt}"));
    const std::string grace = streamed(b[2].steps[1], "Grace", "hello there");
    CHECK(grace.starts_with("**Grace** (Mock) heard: hello there\n\n"));
    CHECK(ada.substr(ada.find("\n\n")) == grace.substr(grace.find("\n\n")));    // the rest is the same for every AI
}

void fillIn() {
    CHECK(mockFillIn("{ai}: {prompt} ({ai})", "Ada", "hi") == "Ada: hi (Ada)");
    // A prompt holding the placeholders is said as it is, not filled in again.
    CHECK(mockFillIn("{prompt}!", "Ada", "{ai} {prompt}") == "{ai} {prompt}!");
    CHECK(mockFillIn("no placeholders", "Ada", "hi") == "no placeholders");
}

void page() {
    using nexus::server::mockSignInPage;
    const std::string path = "/nexus-signin/" + std::string(64, 'a');
    // The URL the helper hands over is a local sign-in page, which the window opens for a Mock account.
    CHECK(sync::usesLocalSignInPage("mock") && sync::enrollsByHelper("mock") && sync::hasSignIn("mock"));
    CHECK(sync::isLocalSignInPage("http://127.0.0.1:49152" + path));
    // The page: one focused button, the account shown as mock@localhost; fetching it does not sign in.
    auto a = mockSignInPage("GET " + path + " HTTP/1.1\r\nHost: x\r\n\r\n", path, "mock", false);
    CHECK(!a.signedIn && a.response.starts_with("HTTP/1.1 200 OK\r\n"));
    CHECK(has(a.response, "mock@localhost") && has(a.response, "method=\"post\"") && has(a.response, "autofocus"));
    CHECK(has(a.response, "not a real AI"));
    // The button (a POST of the page) signs in.
    a = mockSignInPage("POST " + path + " HTTP/1.1\r\n\r\n", path, "mock2", false);
    CHECK(a.signedIn && a.response.starts_with("HTTP/1.1 200 OK\r\n") && has(a.response, "mock2@localhost"));
    // --auto: fetching the page signs in.
    a = mockSignInPage("GET " + path + " HTTP/1.1\r\n\r\n", path, "mock", true);
    CHECK(a.signedIn && has(a.response, "Signed in"));
    // Another path, a path that only starts the same, or another method: not found, never signed in.
    for (const std::string& request : {"GET /nexus-signin/" + std::string(64, 'b') + " HTTP/1.1\r\n\r\n",
                                       "GET " + path + "x HTTP/1.1\r\n\r\n", "PUT " + path + " HTTP/1.1\r\n\r\n",
                                       std::string()}) {
        a = mockSignInPage(request, path, "mock", true);
        CHECK(!a.signedIn && a.response.starts_with("HTTP/1.1 404 Not Found\r\n"));
    }
}

void names() {
    CHECK(accounts::productName("mock") == "Mock");
    CHECK(accounts::shownAIName("Mock-2") == "Mock 2");
    CHECK(accounts::mockAddress("mock1") == "mock1@localhost");
    CHECK(accounts::defaultEmail("mock", "mock2") == "mock2@localhost");
    CHECK(accounts::defaultEmail("claude", "main").empty() && accounts::defaultEmail("codex", "main").empty());
}

} // namespace

int main() {
    script();
    fillIn();
    page();
    names();
    if (failures != 0) {
        std::fprintf(stderr, "mock_provider_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("mock_provider_test: ok\n");
    return 0;
}
