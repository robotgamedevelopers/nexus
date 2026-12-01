#include "server/driver_messages.h"

#include <array>
#include <cstdio>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <utility>

#include "policy/host.h"
#include "pr/json.h"

namespace nexus::server {

namespace {

// The rules are the server policy's (policy/rules/server/classify.star): this file hands over a code and a cause and
// takes back an id. One interpreter for the applied bundle and one for this build's packaged rules, which answer when
// the applied one cannot (an older bundle that has no driver_message, an edit that fails), so an error is never left
// unclassified by a policy fault. The interpreters are called under the mutex, from whichever thread classifies.
struct Classifier {
    std::mutex mutex;
    policy::Host applied{"server"};
    policy::Host packaged{"server"};
    std::function<std::string()> bundlePath;
    // Every id answered, so a string_view of one stays valid for the life of the process (the ids are few).
    std::set<std::string, std::less<>> ids;
    // The packaged rules never change while the process runs: their answers are kept (bounded), so a random walk that
    // asks thousands of times compiles nothing and evaluates each distinct error once.
    std::map<std::pair<std::string, std::string>, std::string_view, std::less<>> packagedAnswers;
    std::string lastProblem;
};

Classifier& classifier() {
    static Classifier* const c = new Classifier; // never destroyed: classification may run while statics end
    return *c;
}

PrStringView pr(std::string_view s) { return {s.data(), s.size()}; }

std::string context(std::string_view code, std::string_view cause) {
    std::unique_ptr<PrJsonWriter, decltype(&prJsonWriterDestroy)> w(prJsonWriterCreate(), prJsonWriterDestroy);
    prJsonWriterBeginObject(w.get());
    prJsonWriterKey(w.get(), pr("code"));
    prJsonWriterString(w.get(), pr(code));
    prJsonWriterKey(w.get(), pr("cause"));
    prJsonWriterString(w.get(), pr(cause));
    prJsonWriterEndObject(w.get());
    const auto text = prJsonWriterText(w.get());
    return std::string(text.data, text.size);
}

// A message id as the policy may give one: 1 to 64 of a-z, 0-9 and _.
bool validId(std::string_view id) {
    if (id.empty() || id.size() > 64) return false;
    for (const char c : id) {
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
    }
    return true;
}

// The ids in a JSON answer (one string, or a list of strings), or why not.
bool parseIds(const std::string& answer, bool list, std::vector<std::string>& out, std::string& why) {
    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> doc(prJsonCreate(), prJsonDestroy);
    auto* d = doc.get();
    const auto item = [&](uint32_t node) {
        const auto text = prJsonString(d, node);
        if (prJsonKind(d, node) != PrJsonKind_String || !validId({text.data, text.size})) return false;
        out.emplace_back(text.data, text.size);
        return true;
    };
    if (!prJsonParse(d, pr(answer), nullptr)) {
        why = "answered no JSON";
        return false;
    }
    if (!list) {
        if (item(0)) return true;
        why = "answered " + answer.substr(0, 80) + ", not a message id (a-z, 0-9 and _)";
        return false;
    }
    if (prJsonKind(d, 0) != PrJsonKind_Array || prJsonCount(d, 0) == 0 || prJsonCount(d, 0) > 256) {
        why = "answered no list of message ids";
        return false;
    }
    for (uint32_t i = 0; i < prJsonCount(d, 0); ++i) {
        if (!item(prJsonElement(d, 0, i))) {
            why = "answered a list holding something other than a message id";
            return false;
        }
    }
    return true;
}

// The applied policy's answer to `event`, read by `parse`; when it has none, said once in the log, the packaged rules'.
// False when neither answers, which is said too.
template <typename Parse>
bool ask(Classifier& c, const char* event, const std::string& ctx, Parse parse) {
    std::string why;
    const std::string path = c.bundlePath ? c.bundlePath() : std::string();
    if (!path.empty()) {
        const std::string answer = c.applied.decide(path, event, ctx, why);
        if (why.empty() && parse(answer, why)) {
            c.lastProblem.clear();
            return true;
        }
        const std::string problem = "the server policy " + path + "'s " + event + " " + why;
        if (problem != c.lastProblem) {
            std::fprintf(stderr, "nexus-server: %s; this build's packaged rules (policy/rules/server/classify.star) "
                "classify driver errors until it answers\n", problem.c_str());
            c.lastProblem = problem;
        }
        why.clear();
    }
    const std::string answer = c.packaged.decide("", event, ctx, why);
    if (why.empty() && parse(answer, why)) return true;
    std::fprintf(stderr, "nexus-server: the packaged server policy's %s %s\n", event, why.c_str());
    return false;
}

std::string_view intern(Classifier& c, std::string id) { return *c.ids.insert(std::move(id)).first; }

constexpr std::string_view kLauncherPrefix = "Nexus driver policy: ";

} // namespace

void classifyWith(std::function<std::string()> bundlePath) {
    Classifier& c = classifier();
    const std::lock_guard<std::mutex> lock(c.mutex);
    c.bundlePath = std::move(bundlePath);
    c.lastProblem.clear();
}

std::string_view driverMessageId(std::string_view code, std::string_view cause) {
    Classifier& c = classifier();
    const std::lock_guard<std::mutex> lock(c.mutex);
    const bool packagedOnly = !c.bundlePath || c.bundlePath().empty();
    if (packagedOnly) {
        const auto kept = c.packagedAnswers.find(std::make_pair(std::string(code), std::string(cause)));
        if (kept != c.packagedAnswers.end()) return kept->second;
    }
    std::vector<std::string> id;
    const bool answered = ask(c, "driver_message", context(code, cause),
        [&](const std::string& answer, std::string& why) {
            id.clear();
            return parseIds(answer, false, id, why);
        });
    if (!answered) return kUnrecognized;
    const std::string_view out = intern(c, std::move(id.front()));
    if (packagedOnly) {
        if (c.packagedAnswers.size() >= 4096) c.packagedAnswers.clear();
        c.packagedAnswers.emplace(std::make_pair(std::string(code), std::string(cause)), out);
    }
    return out;
}

std::vector<std::string_view> driverMessageIds() {
    Classifier& c = classifier();
    const std::lock_guard<std::mutex> lock(c.mutex);
    std::vector<std::string> ids;
    ask(c, "driver_message_ids", "{}", [&](const std::string& answer, std::string& why) {
        ids.clear();
        return parseIds(answer, true, ids, why);
    });
    std::vector<std::string_view> out;
    bool unrecognized = false;
    for (auto& id : ids) {
        unrecognized = unrecognized || id == kUnrecognized;
        out.push_back(intern(c, std::move(id)));
    }
    if (!unrecognized) out.push_back(kUnrecognized);
    return out;
}

MessageShown driverMessageShown(std::string_view id) {
    if (id == "server_stopping" || id == "session_fresh") return MessageShown::Quiet;
    for (const std::string_view shown : {"conversation_not_resumed", "model_unavailable", "effort_unavailable",
                                         "setting_refused", "image_not_seen"}) {
        if (id == shown) return MessageShown::Shown;
    }
    return MessageShown::Broken;
}

std::string causeInWords(std::string_view cause) {
    if (cause.substr(0, kLauncherPrefix.size()) == kLauncherPrefix) cause.remove_prefix(kLauncherPrefix.size());
    std::string out(cause);
    if (!out.empty() && out[0] >= 'a' && out[0] <= 'z') out[0] = static_cast<char>(out[0] - 'a' + 'A');
    return out;
}

std::string harnessName(std::string_view harness) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 5> kNames{{
        {"claude", "Claude"}, {"codex", "Codex"}, {"antigravity", "Antigravity"}, {"grok", "Grok"}, {"muse", "Muse"}}};
    for (const auto& [key, name] : kNames) {
        if (harness == key) return std::string(name);
    }
    if (harness.empty()) return "harness";
    std::string out(harness);
    if (out[0] >= 'a' && out[0] <= 'z') out[0] = static_cast<char>(out[0] - 'a' + 'A');
    return out;
}

} // namespace nexus::server
