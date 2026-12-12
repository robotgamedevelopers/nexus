// Unit tests of driver errors in plain words (src/server/driver_messages.h): every error string the drivers emit, read
// from their sources (drivers/rpc/nexus_rpc, drivers/claude/src, policy), and every report of the server's own about a
// driver that failed (src/server/supervisor.cpp), maps to a message id other than "unrecognized"; the shipped server
// policy words every id; and the words name the AI and its harness. Reads files of this checkout, and runs nothing.

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

#include "server/driver_messages.h"
#include "sync/hub.h"

namespace {

using namespace nexus;
using namespace nexus::server;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

std::string read(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
}

struct Emitted {
    std::string where;
    std::string code;
    std::string cause;
};

// The error strings a driver's source emits, with their codes where the source says them.
std::vector<Emitted> emitted() {
    const std::filesystem::path root = NEXUS_SOURCE_DIR;
    std::vector<Emitted> out;
    const auto scan = [&](const std::filesystem::path& file, const std::regex& re, auto code) {
        const std::string text = read(file);
        for (std::sregex_iterator it(text.begin(), text.end(), re), end; it != end; ++it) {
            out.push_back({file.filename().string(), code(*it), (*it)[2].str()});
        }
    };
    // Python (the RPC drivers and the launcher): Failure("...", "code") with harness its default, error("code", "...").
    // A --check run's CheckFailure is read by the health check alone (server/ai_health.h judge), never by a session.
    const std::regex failure(R"re(\bFailure\(\s*()f?"((?:[^"\\]|\\.)*)"(?:\s*,\s*"([a-z-]+)")?)re");
    const std::regex error(R"re(\berror\(\s*"([a-z-]+)",\s*f?"((?:[^"\\]|\\.)*)")re");
    std::vector<std::filesystem::path> python;
    for (const auto& e : std::filesystem::directory_iterator(root / "drivers/rpc/nexus_rpc")) {
        if (e.path().extension() == ".py") python.push_back(e.path());
    }
    python.push_back(root / "policy/ai_identity.py");
    for (const auto& file : python) {
        scan(file, failure, [](const std::smatch& m) { return m[3].matched ? m[3].str() : std::string("harness"); });
        scan(file, error, [](const std::smatch& m) { return m[1].str(); });
    }
    // The launcher's refusals (policy): "nexus driver policy: " and the ValueError's words, code other.
    const std::regex launcher(R"re(raise ValueError\(\s*()f?"((?:[^"\\]|\\.)*)")re");
    for (const char* file : {"policy/ai_identity.py", "policy/nexus_policy.py"}) {
        const std::string text = read(root / file);
        for (std::sregex_iterator it(text.begin(), text.end(), launcher), end; it != end; ++it) {
            out.push_back({file, "other", "nexus driver policy: " + (*it)[2].str()});
        }
    }
    // TypeScript (the Claude driver): the methods that emit an error, and the error objects with a cause. A string is
    // in backticks or single quotes; each quote has its own pattern (libc++'s regex takes no back reference in a
    // lookahead).
    for (const auto& e : std::filesystem::directory_iterator(root / "drivers/claude/src")) {
        if (e.path().extension() != ".ts") continue;
        const std::string text = read(e.path());
        for (const char* q : {"`", "'"}) {
            const std::string lit = std::string(q) + "([^" + q + "]*)" + q;
            const std::regex call("(refuseCredential|fail|refuse)\\(\\s*" + lit);
            const std::regex cause("cause:\\s*" + lit);
            const std::regex direct("this\\.error\\(\\s*" + lit + "[^;]*?'(protocol|no-credential|harness|other|"
                                    "usage-limit|model-limit|session-not-found|unreachable)'\\s*[,)]");
            for (std::sregex_iterator it(text.begin(), text.end(), call), end; it != end; ++it) {
                const std::string m = (*it)[1].str();
                out.push_back({e.path().filename().string(),
                               m == "refuseCredential" ? "no-credential" : m == "fail" ? "harness" : "protocol",
                               (*it)[2].str()});
            }
            for (std::sregex_iterator it(text.begin(), text.end(), cause), end; it != end; ++it) {
                // The object's code, when it says one before the object ends; else other.
                const std::string after = text.substr(static_cast<std::size_t>(it->position() + it->length()), 400);
                std::smatch c;
                const std::string code = std::regex_search(after, c, std::regex("code:\\s*'([a-z-]+)'")) &&
                    after.find('}') > static_cast<std::size_t>(c.position()) ? c[1].str() : std::string("other");
                out.push_back({e.path().filename().string(), code, (*it)[1].str()});
            }
            for (std::sregex_iterator it(text.begin(), text.end(), direct), end; it != end; ++it) {
                out.push_back({e.path().filename().string(), (*it)[2].str(), (*it)[1].str()});
            }
        }
    }
    return out;
}

void every_driver_string_is_mapped(DriverMessages& messages) {
    const auto all = emitted();
    // The scan finds the drivers' errors: if it found few, the sources moved and this test must follow them.
    CHECK(all.size() >= 80);
    for (const Emitted& e : all) {
        const auto id = messages.id(e.code, e.cause);
        if (id == kUnrecognized) {
            std::fprintf(stderr, "unmapped driver error (%s, code %s): %s\n", e.where.c_str(), e.code.c_str(),
                         e.cause.c_str());
            ++failures;
        }
    }
}

void the_servers_reports_are_mapped(DriverMessages& messages) {
    // What Supervisor says of a driver that failed (code "server"), and the held starts' last causes.
    const std::vector<std::pair<std::string, std::string>> reports = {
        {"server", "ada's driver did not say hello within 10 s, so it was ended. Check that \"x\" is a nexus driver "
                   "(docs/driver-protocol.md)."},
        {"server", "ada's driver speaks driver protocol version 2, and this nexus-server speaks 1, so it was ended."},
        {"server", "ada's driver names \"steer\" in its hello without \"settled\", which a driver that takes steers or "
                   "follow-ups must also name, so it was ended."},
        {"server", "ada's driver wrote text before its hello, which breaks the driver protocol, so it was ended."},
        {"server", "ada's driver wrote a line the server refused (bad json), so it was ended."},
        {"server", "ada's driver closed its stdout while it ran, so it was ended."},
        {"server", "ada's driver exited with status 1."},
        {"server", "ada's driver was ended by signal 9 (Killed)."},
        {"server", "ada's driver could not be started: no program is configured."},
        {"server", "ada's harness is using an API key, and nexus uses subscription logins only, so its driver was "
                   "ended."},
        {"server", "nexus-server is stopping, so ada's driver was ended."},
        {"server", "ada's driver does not support the limit to its directory (its hello lists no \"limit\" feature), "
                   "and ada is limited, so it was ended."},
        {"server", "ada's driver did not end the stopped turn within 10 s, so it was ended."},
        {"starts-held", "ada's driver exited with status 1."},
    };
    for (const auto& [code, text] : reports) {
        const auto id = messages.id(code, text);
        if (id == kUnrecognized) {
            std::fprintf(stderr, "unmapped server report: %s\n", text.c_str());
            ++failures;
        }
    }
}

void the_active_policy_classifies_driver_failures(DriverMessages& messages) {
    sync::MemoryStore store;
    sync::Hub hub(store, {}, nullptr, [] {
        return (std::filesystem::path(NEXUS_SOURCE_DIR) / "tests/server/driver_failure.bundle.json").string();
    });
    std::string why;
    CHECK(hub.driverFailure("Custom", "FoRK Failure", why) == "model_unavailable");
    CHECK(why.empty());
    CHECK(hub.driverFailure("malformed", "anything", why).empty());
    CHECK(!why.empty());
    // Older bundles have no driver_failure decision. The packaged interpreter
    // remains independent, so a refused answer cannot replace its rules.
    CHECK(hub.driverFailure("rate-limit", "RPC", why).empty());
    CHECK(!why.empty());
    CHECK(messages.id("rate-limit", "RPC") == "rate_limited");
    CHECK(messages.id("Custom", "FoRK Failure") == kUnrecognized);
    CHECK(messages.id("starts-held", "CAN'T REACH host: RPC") == "provider_unreachable");
    CHECK(messages.id("other", "API KEY and RPC") == "subscription_required");
    CHECK(messages.id("RATE-LIMIT", "ordinary") == kUnrecognized);
}

void long_causes_keep_their_message_ids(DriverMessages& messages) {
    // Exercise the hub and the packaged fallback with a four-byte character across
    // the cut. A partial character would make the JSON passed to Starlark invalid.
    sync::MemoryStore store;
    sync::Hub hub(store);
    constexpr std::size_t limit = 64 * 1024;
    const auto check = [&](const char* code, std::string cause, const char* id) {
        cause.resize(limit - 2, ' ');
        cause += "\xF0\x9F\x98\x80";
        cause.resize((1 << 20) - 256, 'x');
        const auto original = cause;
        std::string why;
        CHECK(hub.driverFailure(code, cause, why) == id);
        CHECK(why.empty());
        CHECK(messages.id(code, cause) == id);
        CHECK(cause == original);
    };
    check("harness", "Codex could not load the nexus toolbox", "toolbox_failed");
    check("harness", "No such model", "model_unavailable");
    check("other", "Claude is now using paid extra usage", "extra_usage");

    // A complete match ending at the limit counts. A higher priority match beyond it does not.
    const std::string model = "NO SUCH MODEL";
    const auto prefix = std::string(limit - model.size(), ' ') + model;
    CHECK(messages.id("harness", prefix) == "model_unavailable");
    CHECK(messages.id("harness", " " + prefix) == kUnrecognized);
    CHECK(messages.id("harness", prefix + " building toolbox:") == "model_unavailable");

    // The last continuation of a four-byte character requires all three steps.
    // A fourth continuation used to walk back into the preceding ASCII text.
    const auto beforeCut = std::string(limit - 3 - model.size(), ' ') + model;
    CHECK(messages.id("harness", beforeCut + "\xF0\x9F\x98\x80") == "model_unavailable");
    const auto malformed = model + std::string(limit - 3 - model.size(), ' ') + std::string(4, '\x80');
    std::string why;
    CHECK(hub.driverFailure("harness", malformed, why).empty());
    CHECK(why == "Invalid UTF-8 at the driver failure cause boundary.");
    CHECK(messages.id("harness", malformed) == kUnrecognized);
}

void the_ids_are_the_right_ones(DriverMessages& messages) {
    // The person's own claude the Claude driver runs: none named, not runnable, or older than measured.
    CHECK(messages.id("other", "no Claude executable is named: the driver runs only the one --claude names") ==
          "claude_not_usable");
    CHECK(messages.id("other", "the Claude executable /u/claude is Claude Code 2.1.289, older than 2.1.322") ==
          "claude_not_usable");
    CHECK(messages.id("other", "the Claude executable /u/claude could not be started (No such file)") ==
          "claude_not_usable");
    CHECK(driverMessageShown("claude_not_usable") == MessageShown::Broken);
    // The coordinator's two live cases, and the common ones.
    CHECK(messages.id("harness", "The harness failed to start or returned an invalid or late RPC response.") ==
          "harness_unresponsive");
    CHECK(messages.id("other", "nexus driver policy: cy's home folder (/Volumes/external/cy) can't be read: "
                                   "macOS hasn't given nexus-server access to that drive or folder.") ==
          "home_unreadable");
    CHECK(messages.id("other", "nexus driver policy: no_sandbox must be boolean") == "launcher_setup");
    CHECK(messages.id("no-credential", "Codex requires a ChatGPT subscription login.") == "sign_in_needed");
    // A provider not reached is never a sign-in (reach.py, reach.ts), whatever the cause quotes of the refusal.
    CHECK(messages.id("unreachable", "Can't reach Google (oauth2.googleapis.com: no DNS answer), so the login "
                                         "could not be checked.") == "provider_unreachable");
    CHECK(messages.id("starts-held", "Can't reach Google (oauth2.googleapis.com: no DNS answer), so the login "
                                         "could not be checked.") == "provider_unreachable");
    CHECK(messages.id("harness", "Codex reported that application network permission was revoked.") ==
          "provider_access_denied");
    for (const auto cause : {"Codex could not load the nexus toolbox: RPC handshake failed",
                             "Antigravity failed the turn: it refused the nexus tool nexus_sprint",
                             "Antigravity failed the turn: its agent could not start: agent executor error: building toolbox: tools/list failed",
                             "The harness refused session/new: building toolbox: tools/list failed"}) {
        CHECK(messages.id("harness", cause) == "toolbox_failed");
    }
    CHECK(driverMessageShown("toolbox_failed") == MessageShown::Shown);
    CHECK(driverMessageShown("provider_access_denied") == MessageShown::Broken);
    CHECK(driverMessageShown("provider_unreachable") == MessageShown::Broken);
    CHECK(messages.id("usage-limit", "anything") == "usage_limit");
    CHECK(messages.id("account-verification", "anything") == "account_verification");
    CHECK(messages.id("harness", "Google requires this Antigravity account to be verified before it answers.") ==
          "account_verification");
    CHECK(driverMessageShown("account_verification") == MessageShown::Broken);
    CHECK(messages.id("harness", "Claude ended the turn with an error (error_during_execution): Prompt is too long")
          == "conversation_too_long");
    CHECK(messages.id("session-not-found", "The harness could not find the saved conversation.") ==
          "conversation_not_resumed");
    CHECK(messages.id("starts-held", "ada's driver did not say hello within 10 s") == "driver_keeps_failing");
    // A held start whose last cause was the launcher's unreadable home says that, not that it kept failing.
    CHECK(messages.id("starts-held", "nexus driver policy: cy's home folder (/x) can't be read") ==
          "home_unreadable");
    CHECK(messages.id("server", "ada's driver exited with status 1.") == "driver_crashed");
    CHECK(messages.id("other", "something nobody wrote yet") == kUnrecognized);
    // Paid extra usage is the person's choice (Glenn, 2026-12-03): one plain notice, never a failure or a sign-in.
    CHECK(messages.id("other", "claude-main is now using paid extra usage") == "extra_usage");
    CHECK(driverMessageShown("extra_usage") == MessageShown::Shown);
    CHECK(messages.id("no-credential", "claude-main is now using paid extra usage") == "sign_in_needed");
    CHECK(causeInWords("nexus driver policy: cy's home folder") == "Cy's home folder");
    CHECK(harnessName("codex") == "Codex" && harnessName("") == "harness" && harnessName("ollama") == "Ollama");
}

// Which ids stay a notice and which only mark the session (Glenn, 2026-11-29: "Hide these..." and "if the session is
// broken, just make the cursor red. the end.").
void the_failures_are_quiet_and_the_answers_stay(DriverMessages& messages) {
    CHECK(driverMessageShown("model_unavailable") == MessageShown::Shown);
    CHECK(driverMessageShown("effort_unavailable") == MessageShown::Shown);
    CHECK(driverMessageShown("server_stopping") == MessageShown::Quiet);
    CHECK(driverMessageShown(messages.id("session-fresh", "x")) == MessageShown::Quiet);
    for (const std::string_view id : {"sign_in_needed", "usage_limit", "driver_crashed", "harness_unresponsive",
                                      "driver_keeps_failing", "turn_failed", "unrecognized"}) {
        CHECK(driverMessageShown(id) == MessageShown::Broken);
    }
    CHECK(driverMessageShown(messages.id("no-credential", "x")) == MessageShown::Broken);
    CHECK(driverMessageShown(messages.id("server", "nexus-server is stopping, so ada's driver was ended.")) ==
          MessageShown::Quiet);
}

void the_policy_words_every_shown_id(DriverMessages& messages) {
    const std::string config = read(std::filesystem::path(NEXUS_SOURCE_DIR) / "policy/rules/config.json");
    const auto block = config.find("\"driver_messages\"");
    CHECK(block != std::string::npos);
    const std::string words = config.substr(block, config.find("\n  }", block) - block);
    // Only an id that is still a transcript notice is worded: the failures are in the log and the cursor.
    std::vector<std::string> shown;
    for (const auto& id : messages.ids()) {
        if (driverMessageShown(id) == MessageShown::Shown) shown.push_back(id);
    }
    CHECK(shown.size() == 7);
    for (const auto& id : shown) {
        if (words.find("\"" + std::string(id) + "\":") == std::string::npos) {
            std::fprintf(stderr, "policy/rules/config.json driver_messages words no %.*s\n", int(id.size()), id.data());
            ++failures;
        }
    }
    sync::MemoryStore store;
    sync::Hub hub(store);
    const auto said = [&](std::string_view id, const std::string& ai, const std::string& harness,
                          const std::string& cause = {}) {
        return hub.policyNotice("driver_error", {{"id", std::string(id)}, {"ai", ai}, {"harness", harnessName(harness)},
                                                 {"harness_id", harness}, {"cause", causeInWords(cause)}});
    };
    CHECK(said("toolbox_failed", "ada", "codex", "Codex could not load the nexus toolbox: handshake failed") ==
          "Ada's tools are unavailable. Codex could not load the nexus toolbox: handshake failed");
    CHECK(said("extra_usage", "rowan", "claude") == "Rowan's Claude account is now using paid extra usage. Rowan carries on.");
    CHECK(said("model_unavailable", "ada", "codex") ==
          "Ada's Codex doesn't offer that model, so it keeps the one it had. /model lists the choices.");
    for (const auto& id : shown) {
        const std::string text = said(id, "ada", "claude", "a cause");
        CHECK(!text.empty() && text.rfind("Notice policy", 0) != 0);
        CHECK(text.find("{") == std::string::npos);
    }
}

} // namespace

int main() {
    DriverMessages messages;
    every_driver_string_is_mapped(messages);
    the_servers_reports_are_mapped(messages);
    the_active_policy_classifies_driver_failures(messages);
    long_causes_keep_their_message_ids(messages);
    the_ids_are_the_right_ones(messages);
    the_failures_are_quiet_and_the_answers_stay(messages);
    the_policy_words_every_shown_id(messages);
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("driver_messages_test: ok\n");
    return 0;
}
