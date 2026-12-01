// THROWAWAY differential check: the C++ rules before the port vs the Starlark rules. Never merged.
#include <set>
#include "server/driver_messages.h"

#include <algorithm>
#include <array>
#include <utility>

namespace legacy { using namespace nexus::server;

namespace {

struct Rule {
    std::string_view id;
    std::vector<std::string_view> codes;    // empty: any code
    std::vector<std::string_view> words;    // lower-case; empty: the code alone decides
};

// In order: the first rule whose code and any one of whose words match wins. The specific before the general: a
// report that quotes a launcher's or a sign-in's cause (the server's "stopped starting ... The last: <cause>") is told
// by that cause; then what the server says of a driver that failed; then the harnesses' many ways of saying one thing.
const std::vector<Rule>& rules() {
    static const std::vector<Rule> kRules = {
    {"session_fresh", {"session-fresh"}, {}},
    {"home_unreadable", {}, {"home folder (", "home folder "}},
    {"launcher_setup", {}, {"nexus driver policy:"}},
    {"sign_in_needed", {"no-credential"}, {}},
    {"usage_limit", {"usage-limit", "model-limit"}, {}},
    {"usage_limit", {}, {"exhausted its included usage"}},
    {"rate_limited", {}, {"rate limit"}},
    {"subscription_required", {}, {"subscription", "billing", "api key", "billing an api", "overage", "paid extra usage",
                                   "would bill"}},
    {"conversation_too_long", {}, {"prompt is too long", "context length", "context window", "too many tokens",
                                   "conversation is too long"}},
    {"conversation_not_resumed", {"session-not-found"}, {}},
    {"conversation_not_resumed", {}, {"could not find the saved conversation", "does not know the session",
                                      "could not be resumed"}},
    {"driver_keeps_failing", {kStartsHeldCode}, {}},
    {"driver_keeps_failing", {}, {"stopped starting"}},
    {"server_stopping", {}, {"nexus-server is stopping"}},
    {"model_unavailable", {}, {"no such model", "did not take the model"}},
    {"effort_unavailable", {}, {"effort"}},
    {"setting_refused", {}, {"setting is not a harness identifier"}},
    {"image_not_seen", {}, {"pasted image"}},
    {"version_unsupported", {}, {"this antigravity version", "this grok version", "cannot accept ai context",
                                 "cannot append ai instructions"}},
    {"working_folder", {}, {"cannot work in "}},
    {"workspace_limit", {}, {"workspace limit", "limit to its directory", "limited to its directory",
                             "workspace file tools", "sandbox", "bwrap", "apparmor", "permission profile"}},
    {"account_setup", {}, {"the account ", "home is not set", "account directory", "private chat directory",
                           "an account name"}},
    {"startup_arguments", {}, {"invalid startup arguments", "fix the driver's line", "no program is configured",
                               "could not be started"}},
    {"login_unconfirmed", {}, {"verified claude login", "verified account credential", "verified email",
                               "could not verify", "did not confirm", "browser-linked account", "personal workspace",
                               "signed out", "provider sign-in", "login cannot be used"}},
    {"protocol_mismatch", {"protocol"}, {}},
    {"protocol_mismatch", {}, {"driver protocol", "the server sent", "server message arrived", "send of turn",
                               "line the server refused", "line the driver refused", "wrote a second hello",
                               "before its hello", "in its hello"}},
    {"driver_crashed", {kServerCode}, {"'s driver exited", "'s driver was ended by signal", "closed its"}},
    {"harness_unresponsive", {}, {"rpc", "pending notifications", "unexpected response", "invalid session id",
                                  "non-text output", "did not say hello", "did not end the stopped turn", "ended the turn before completion",
                                  "did not complete the turn", "harness did not start", "the harness refused",
                                  "isolated harness could not start", "cannot listen on 127.0.0.1"}},
    {"turn_failed", {}, {"failed the turn", "ended the turn with an error", "the driver failed",
                         "did not stop the turn"}},
    };
    return kRules;
}

bool contains(std::string_view text, std::string_view lowerWord) {
    if (lowerWord.size() > text.size()) return false;
    for (std::size_t i = 0; i + lowerWord.size() <= text.size(); ++i) {
        bool same = true;
        for (std::size_t k = 0; k < lowerWord.size() && same; ++k) {
            char c = text[i + k];
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            same = c == lowerWord[k];
        }
        if (same) return true;
    }
    return false;
}

constexpr std::string_view kLauncherPrefix = "Nexus driver policy: ";

} // namespace

std::string_view driverMessageId(std::string_view code, std::string_view cause) {
    for (const Rule& r : rules()) {
        if (r.codes.size() != 0 && std::find(r.codes.begin(), r.codes.end(), code) == r.codes.end()) continue;
        if (r.words.size() == 0) return r.id;
        for (const std::string_view w : r.words) {
            if (contains(cause, w)) return r.id;
        }
    }
    return kUnrecognized;
}

}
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
    // The launcher's refusals (policy): "Nexus driver policy: " and the ValueError's words, code other.
    const std::regex launcher(R"re(raise ValueError\(\s*()f?"((?:[^"\\]|\\.)*)")re");
    for (const char* file : {"policy/ai_identity.py", "policy/nexus_policy.py"}) {
        const std::string text = read(root / file);
        for (std::sregex_iterator it(text.begin(), text.end(), launcher), end; it != end; ++it) {
            out.push_back({file, "other", "Nexus driver policy: " + (*it)[2].str()});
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
                                    "usage-limit|model-limit|session-not-found)'\\s*[,)]");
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

} // namespace

int main() {
    std::vector<std::string> causes;
    for (const auto& e : emitted()) causes.push_back(e.cause);
    for (const char* s : {"ada's driver did not say hello within 10 s, so it was ended.", "ada's driver exited with status 1.",
             "ada's driver was ended by signal 9 (Killed).", "nexus-server is stopping, so ada's driver was ended.",
             "ada's driver closed its stdout while it ran, so it was ended.", "something nobody wrote yet", "",
             "wor\xe2\x84\xaaspace limit", "\xc4\xb0nvalid startup arguments", "RPC", "Rate Limit",
             "Nexus driver policy: cy's home folder (/x) can't be read"}) causes.push_back(s);
    {
        const std::string t = read(std::filesystem::path(NEXUS_SOURCE_DIR) / "tests/server/driver_message_cases.json");
        std::regex re(R"re("cause":"((?:[^"\\]|\\.)*)")re");
        for (std::sregex_iterator it(t.begin(), t.end(), re), end; it != end; ++it) causes.push_back((*it)[1].str());
    }
    const std::vector<std::string> codes = {"session-fresh", "no-credential", "usage-limit", "model-limit", "session-not-found",
        "starts-held", "server", "protocol", "harness", "other", "x"};
    int n = 0, bad = 0;
    for (const auto& code : codes) {
        for (const auto& cause : causes) {
            for (const auto& variant : {cause, std::string("Prefix ") + cause + " suffix"}) {
                ++n;
                const auto a = legacy::driverMessageId(code, variant);
                const auto b = driverMessageId(code, variant);
                if (a != b) {
                    ++bad;
                    std::fprintf(stderr, "DIFF [%s] %s: legacy %.*s starlark %.*s\n", code.c_str(), variant.c_str(),
                                 int(a.size()), a.data(), int(b.size()), b.data());
                }
            }
        }
    }
    std::vector<std::string_view> li;
    for (const auto& r : legacy::rules()) if (std::find(li.begin(), li.end(), r.id) == li.end()) li.push_back(r.id);
    li.push_back(kUnrecognized);
    const auto si = driverMessageIds();
    if (li != si) { ++bad; std::fprintf(stderr, "DIFF ids\n"); }
    std::printf("compared %d, %d differ, legacy rules %zu\n", n, bad, legacy::rules().size());
    return bad != 0;
}
