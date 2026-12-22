#include "server/driver_messages.h"

#include <algorithm>
#include <array>
#include <utility>

namespace nexus::server {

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
    // A toolbox refusal leaves the AI unable to start. Show the cause even if it quotes
    // a more general error such as an RPC failure or a permission problem.
    {"toolbox_failed", {"harness"}, {"could not load the nexus toolbox", "refused the nexus tool ",
                                     "building toolbox:", "advertises an invalid parameter schema"}},
    {"home_unreadable", {}, {"home folder (", "home folder "}},
    {"launcher_setup", {}, {"nexus driver policy:"}},
    // A login that could not be checked because the provider could not be reached (the drivers' reach.py and
    // reach.ts): before sign_in_needed, and never told as one.
    {"provider_access_denied", {"harness"}, {"application network permission was revoked"}},
    {"provider_unreachable", {"unreachable"}, {}},
    {"provider_unreachable", {}, {"can't reach "}},
    {"sign_in_needed", {"no-credential"}, {}},
    // The provider wants the account verified in a browser (Antigravity's VALIDATION_REQUIRED, 2026-12-09): the tab
    // shows the link as the turn's text; the log and the red cursor say why.
    {"account_verification", {"account-verification"}, {}},
    {"account_verification", {}, {"account verification required", "to be verified before it answers"}},
    {"usage_limit", {"usage-limit", "model-limit"}, {}},
    {"usage_limit", {}, {"exhausted its included usage"}},
    {"rate_limited", {"rate-limit"}, {}},
    {"rate_limited", {}, {"rate limit", "overloaded"}},
    // An account drawing on paid extra usage: the person's own choice, and the turn goes on (Glenn, 2026-12-03: "Yes,
    // allow it" and "All accounts should!"). Shown nowhere (Glenn, 2026-12-12: "I don't even want to see this in nexus
    // OK?"): the Claude driver no longer writes it, and a driver from before that does is kept Quiet, never a broken
    // session. Before the subscription rule, whose words it shares.
    {"extra_usage", {"other"}, {"is now using paid extra usage"}},
    {"subscription_required", {}, {"subscription", "billing", "api key", "billing an api", "would bill"}},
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
    // The Claude driver runs only the person's own claude (drivers/claude/src/claude.ts): none named, one that does not
    // run, or one older than the version nexus measured. Its fix (install, `claude update`, or --claude) is in the log.
    {"claude_not_usable", {}, {"no claude executable is named", "--claude ", "the claude executable ",
                               "--version printed no version"}},
    // And a directory the wall grants that is not the directory itself (drivers/claude/src/grant-root.ts,
    // drivers/rpc/nexus_rpc/wall_dirs.py root_refusal): the AI's own, its memory directory, its temporary directory.
    {"working_folder", {}, {"cannot work in ", "memory directory", "ai's directory", "ai's temporary directory",
                            "no temporary directory of its own"}},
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

constexpr std::string_view kLauncherPrefix = "nexus driver policy: ";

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

MessageShown driverMessageShown(std::string_view id) {
    if (id == "server_stopping" || id == "session_fresh" || id == "extra_usage") return MessageShown::Quiet;
    for (const std::string_view shown : {"conversation_not_resumed", "model_unavailable", "effort_unavailable",
                                         "setting_refused", "image_not_seen", "toolbox_failed"}) {
        if (id == shown) return MessageShown::Shown;
    }
    return MessageShown::Broken;
}

std::vector<std::string_view> driverMessageIds() {
    std::vector<std::string_view> ids;
    for (const Rule& r : rules()) {
        if (std::find(ids.begin(), ids.end(), r.id) == ids.end()) ids.push_back(r.id);
    }
    ids.push_back(kUnrecognized);
    return ids;
}

std::string causeInWords(std::string_view cause) {
    if (cause.substr(0, kLauncherPrefix.size()) == kLauncherPrefix) cause.remove_prefix(kLauncherPrefix.size());
    std::string out(cause);
    if (!out.empty() && out[0] >= 'a' && out[0] <= 'z') out[0] = static_cast<char>(out[0] - 'a' + 'A');
    return out;
}

std::string harnessName(std::string_view harness) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 6> kNames{{
        {"claude", "Claude"}, {"codex", "Codex"}, {"antigravity", "Antigravity"}, {"grok", "Grok"}, {"muse", "Muse"},
        {"mock", "Mock"}}};
    for (const auto& [key, name] : kNames) {
        if (harness == key) return std::string(name);
    }
    if (harness.empty()) return "harness";
    std::string out(harness);
    if (out[0] >= 'a' && out[0] <= 'z') out[0] = static_cast<char>(out[0] - 'a' + 'A');
    return out;
}

} // namespace nexus::server
