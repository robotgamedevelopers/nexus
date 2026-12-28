#include "policy/host.h"
#include "policy/stale.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string_view>

#include "pr/json.h"

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

extern "C" {
NexusPolicyHost* nexus_star_open_v1(const char* side, char** error);
char* nexus_star_call_v1(NexusPolicyHost*, const char* path, const char* event, const char* context, char** error);
char* nexus_star_watch_v1(NexusPolicyHost*, const char* path);
uint64_t nexus_star_refresh_v1(NexusPolicyHost*);
uint64_t nexus_star_adopt_v1(NexusPolicyHost*, const char* path, const char* layer, char** error);
bool nexus_star_reject_v1(NexusPolicyHost*);
bool nexus_star_publish_v1(const char* home, const char* expected, char** error);
char* nexus_star_verdict_v1(NexusPolicyHost*, bool applied, const char* why);
void nexus_star_close_v1(NexusPolicyHost*);
void nexus_star_free_v1(char*);
char* nexus_star_stale_v1(const char* side, const char* path);
char* nexus_star_packaged_v1(const char* side, char** error);
}

namespace nexus::policy {
namespace {
std::string take(char* text) {
    std::unique_ptr<char, decltype(&nexus_star_free_v1)> owned(text, nexus_star_free_v1);
    return text ? std::string(text) : std::string();
}
// One of the prompt's three send keys (view.cpp submitPromptKey). A slash command runs the same on each (window.star
// _slash_command), so the window's own command ops that once needed Enter itself (sign_out on /logout, close_session
// on its confirming words) take any of them.
bool sendKey(const char* intent) {
    const std::string_view key(intent);
    return key == "Enter" || key == "Command+Enter" || key == "Command+Shift+Enter";
}
PrStringView pr(std::string_view s) { return {s.data(), s.size()}; }
void strings(PrJsonWriter* w, const char* key, const std::vector<std::string>& values) {
    prJsonWriterKey(w, pr(key));
    prJsonWriterBeginArray(w);
    for (const auto& value : values)
        prJsonWriterString(w, pr(value));
    prJsonWriterEndArray(w);
}
} // namespace

bool publishServerBundle(const std::string& home, const std::string& expected, std::string& why) {
    char* error = nullptr;
    const bool taken = nexus_star_publish_v1(home.c_str(), expected.c_str(), &error);
    why = take(error);
    return taken;
}

Host::Host(const char* side) {
    char* error = nullptr;
    host_ = nexus_star_open_v1(side, &error);
    initError_ = take(error);
}

Host::~Host() { nexus_star_close_v1(host_); }

void Host::watch(const std::string& path) {
    if (!host_) return;
    const auto error = take(nexus_star_watch_v1(host_, path.c_str()));
    if (!error.empty())
        std::fprintf(stderr, "nexus: client policy watcher: %s\n", error.c_str());
}

uint64_t Host::refresh() { return host_ ? nexus_star_refresh_v1(host_) : 0; }

uint64_t Host::adopt(const std::string& path, std::string& why) {
    if (!host_) {
        why = initError_;
        return 0;
    }
    char* error = nullptr;
    const auto generation = nexus_star_adopt_v1(host_, path.c_str(), nullptr, &error);
    why = take(error);
    return generation;
}

uint64_t Host::adoptLayer(const std::string& path, const std::string& layer, std::string& why) {
    if (!host_) {
        why = initError_;
        return 0;
    }
    char* error = nullptr;
    const auto generation = nexus_star_adopt_v1(host_, path.c_str(), layer.c_str(), &error);
    why = take(error);
    return generation;
}

bool Host::reject() { return host_ && nexus_star_reject_v1(host_); }

std::string Host::verdict(bool applied, const std::string& why) {
    return host_ ? take(nexus_star_verdict_v1(host_, applied, why.c_str())) : std::string("no policy host");
}

std::string Host::decide(const std::string& path, const char* event, const std::string& context, std::string& why) {
    if (!host_) {
        why = initError_;
        return {};
    }
    char* error = nullptr;
    ++decisions_;
    auto answer = take(nexus_star_call_v1(host_, path.c_str(), event, context.c_str(), &error));
    why = take(error);
    return answer;
}

std::string staleBundle(const char* side, const std::string& path) {
    const auto why = take(nexus_star_stale_v1(side, path.c_str()));
    if (why.empty())
        return {};
    const auto slash = path.find_last_of("/\\");
    const auto dir = slash == std::string::npos ? std::string(".") : path.substr(0, slash);
    return "WARNING: the applied " + std::string(side) + " policy " + path + " is not the one this build packages (" +
        why + "), and it runs in place of the packaged rules. Re-apply from this build's commit with `nexus-policy "
        "apply " + side + " policy/rules " + dir + "`, or remove " + path + " to use the packaged rules.";
}

LaunchNote clientBundleNote(const std::string& path) {
    const auto why = take(nexus_star_stale_v1("client", path.c_str()));
    if (why.empty()) return {};
    return {"client policy: using the applied bundle " + path + ", which differs from this build's packaged rules (" +
            why + ")", {}};
}

std::string packagedBundle(const char* side, std::string& why) {
    char* error = nullptr;
    auto bundle = take(nexus_star_packaged_v1(side, &error));
    why = take(error);
    return bundle;
}

bool messagePlan(Host& host, const std::string& path, bool client, const char* intent,
    const MessageState& state, MessagePlan& out, std::string& why) {
    std::unique_ptr<PrJsonWriter, decltype(&prJsonWriterDestroy)> w(prJsonWriterCreate(), prJsonWriterDestroy);
    prJsonWriterBeginObject(w.get());
    auto field = [&](const char* name, std::string_view value) {
        prJsonWriterKey(w.get(), pr(name));
        prJsonWriterString(w.get(), pr(value));
    };
    field(client ? "key" : "intent", intent);
    field("text", state.text);
    field("ai", state.aiName);
    field("model", state.model);
    prJsonWriterKey(w.get(), pr("signed_out"));
    prJsonWriterBool(w.get(), state.signedOut);
    field("effort", state.effort);
    field("harness", state.harness);
    if (!client) {
        field("account_email", state.accountEmail);
        field("login_state", state.loginState);
        field("session_name", state.sessionName);
        prJsonWriterKey(w.get(), pr("credits_available"));
        prJsonWriterBool(w.get(), state.creditsAvailable);
        prJsonWriterKey(w.get(), pr("usage"));
        prJsonWriterBeginArray(w.get());
        for (const auto& row : state.usage) {
            prJsonWriterBeginObject(w.get());
            field("harness", row.harness);
            field("account", row.account);
            field("model", row.model);
            prJsonWriterKey(w.get(), pr("active"));
            prJsonWriterBool(w.get(), row.active);
            for (const auto& [key, value] : {std::pair{"minutes", double(row.minutes)},
                    std::pair{"percent", double(row.percent)}, std::pair{"age", double(row.ageMinutes)}}) {
                prJsonWriterKey(w.get(), pr(key));
                prJsonWriterNumber(w.get(), value);
            }
            prJsonWriterEndObject(w.get());
        }
        prJsonWriterEndArray(w.get());
        if (state.usageLookup) {
            const auto& lookup = *state.usageLookup;
            prJsonWriterKey(w.get(), pr("usage_lookup"));
            prJsonWriterBeginObject(w.get());
            field("state", lookup.state);
            field("why", lookup.why);
            for (const auto& [key, value] : {std::pair{"code", double(lookup.code)},
                    std::pair{"ago_seconds", double(lookup.agoSeconds)},
                    std::pair{"next_seconds", double(lookup.nextSeconds)},
                    std::pair{"limit_seconds", double(lookup.limitSeconds)}}) {
                prJsonWriterKey(w.get(), pr(key));
                prJsonWriterNumber(w.get(), value);
            }
            prJsonWriterEndObject(w.get());
        }
        if (state.sessionUsage) {
            const auto& su = *state.sessionUsage;
            prJsonWriterKey(w.get(), pr("session_usage"));
            prJsonWriterBeginObject(w.get());
            if (su.contextUsed) {
                prJsonWriterKey(w.get(), pr("context_used"));
                prJsonWriterNumber(w.get(), double(*su.contextUsed));
            }
            if (su.contextWindow) {
                prJsonWriterKey(w.get(), pr("context_window"));
                prJsonWriterNumber(w.get(), double(*su.contextWindow));
            }
            if (su.hasTokens) {
                prJsonWriterKey(w.get(), pr("input_tokens"));
                prJsonWriterNumber(w.get(), double(su.inputTokens));
                prJsonWriterKey(w.get(), pr("output_tokens"));
                prJsonWriterNumber(w.get(), double(su.outputTokens));
                prJsonWriterKey(w.get(), pr("cached_tokens"));
                prJsonWriterNumber(w.get(), double(su.cachedTokens));
            }
            if (su.costTenThousandths) {
                prJsonWriterKey(w.get(), pr("cost_ten_thousandths"));
                prJsonWriterNumber(w.get(), double(*su.costTenThousandths));
            }
            prJsonWriterEndObject(w.get());
        }
        prJsonWriterKey(w.get(), pr("agents"));
        prJsonWriterBeginArray(w.get());
        for (const auto& [model, effort] : state.agents) {
            prJsonWriterBeginObject(w.get());
            field("model", model);
            field("effort", effort);
            prJsonWriterEndObject(w.get());
        }
        prJsonWriterEndArray(w.get());
    }
    prJsonWriterKey(w.get(), pr("queued"));
    prJsonWriterNumber(w.get(), static_cast<double>(state.queued));
    prJsonWriterKey(w.get(), pr("busy"));
    prJsonWriterBool(w.get(), state.busy);
    if (client) {
        prJsonWriterKey(w.get(), pr("held"));
        prJsonWriterBool(w.get(), state.held);
    }
    prJsonWriterEndObject(w.get());
    const auto ctx = prJsonWriterText(w.get());
    std::string context(ctx.data, ctx.size);
    if (!client && !state.catalog.empty()) {
        context.pop_back();
        context += ",\"catalog\":" + state.catalog + "}";
    }
    if (!client && !state.aiInfo.empty()) {
        context.pop_back();
        context += ",\"identity\":" + state.aiInfo + "}";
    }
    const auto answer = host.decide(path, client ? "app.prompt_key" : "app.message", context, why);
    if (!why.empty())
        return false;

    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> doc(prJsonCreate(), prJsonDestroy);
    auto* d = doc.get();
    if (!prJsonParse(d, pr(answer), nullptr) || prJsonKind(d, 0) != PrJsonKind_Array || prJsonCount(d, 0) > (client ? 128u : 16u)) {
        why = client ? "return a list of up to 128 window commands" : "return a list of up to 16 commands";
        return false;
    }
    MessagePlan plan;
    for (uint32_t i = 0; i < prJsonCount(d, 0); ++i) {
        const auto item = prJsonElement(d, 0, i);
        const auto op = prJsonString(d, prJsonMember(d, item, pr("op")));
        const auto text = prJsonString(d, prJsonMember(d, item, pr("text")));
        const std::string_view name = op.data ? std::string_view(op.data, op.size) : std::string_view();
        if (plan.delivery != Delivery::None) {
            why = "a delivery or native service call must be the last command for a message";
            return false;
        }
        if (!client && name == "native") {
            const auto service = prJsonString(d, prJsonMember(d, item, pr("name")));
            if (!service.data || service.size == 0 || service.size > 128 ||
                    prJsonCount(d, item) != (text.data ? 3u : 2u)) {
                why = "a native call takes a service name and optional text";
                return false;
            }
            plan.delivery = Delivery::Native;
            plan.service.assign(service.data, service.size);
            if (text.data) plan.text.emplace(text.data, text.size);
            continue;
        }
        const auto effort = prJsonMember(d, item, pr("effort"));
        if (!client && name == "set_model" && effort != kPrJsonMissing) {
            const auto value = prJsonString(d, effort);
            if (!text.size || !value.size || prJsonCount(d, item) != 3) {
                why = "set_model takes a model identifier and an optional effort identifier";
                return false;
            }
            plan.effort.emplace(value.data, value.size);
        } else if (prJsonKind(d, item) != PrJsonKind_Object || prJsonCount(d, item) != (text.data ? 2u : 1u)) {
            why = "a command takes an op string and an optional text string";
            return false;
        }
        if (name == "notice" && text.data && text.size > 0 && text.size <= (client ? 1024u : 16384u)) {
            plan.notices.emplace_back(text.data, text.size);
        } else if (name == "draft" && client && text.data && text.size <= 32768) {
            plan.text.emplace(text.data, text.size);
        } else if (client && name == "clear_local" && !text.data && state.signedOut) {
            plan.delivery = Delivery::ClearLocal;
        } else if (name == "sign_out" && client && !text.data && prJsonCount(d, 0) == 1 &&
                   sendKey(intent) && state.text == "/logout") {
            plan.delivery = Delivery::SignOut;
        } else if (!client && name == "update_harness" && !text.data) {
            const auto first = state.text.find_first_not_of(" \t\r\n");
            const auto last = state.text.find_last_not_of(" \t\r\n");
            if (first == std::string::npos || std::string_view(state.text).substr(first, last - first + 1) != "/update") {
                why = "update_harness requires an explicit /update";
                return false;
            }
            plan.delivery = Delivery::UpdateHarness;
        } else if (!client && name == "name" && text.data && text.size <= 1024) {
            plan.delivery = Delivery::Name;
            plan.text.emplace(text.data, text.size);
        } else if (!client && name == "goal") {
            plan.delivery = Delivery::Goal;
            if (text.data) plan.text.emplace(text.data, text.size);
        } else if (!text.data && name == "merge" && prJsonCount(d, 0) == 1) {
            plan.delivery = Delivery::Merge;        // /merge: every session of the AI made one (docs/merge.md)
        } else if (!text.data && name == "close_all" && prJsonCount(d, 0) == 1) {
            plan.delivery = Delivery::CloseAll;     // /close all: every session archived, one fresh one left
        } else if (!client && !text.data && (name == "clear_context" || name == "compact_context")) {
            plan.delivery = name == "clear_context" ? Delivery::Clear : Delivery::Compact;
        } else if (!client && text.data && (name == "set_model" || name == "set_effort")) {
            plan.delivery = name == "set_model" ? Delivery::SetModel : Delivery::SetEffort;
            plan.text.emplace(text.data, text.size);
        } else if (client && !text.data && name == "restart" && prJsonCount(d, 0) == 1) {
            plan.delivery = Delivery::Restart;
        } else if (client && !text.data && (name == "quiet" || name == "loud")) {
            plan.delivery = name == "quiet" ? Delivery::Quiet : Delivery::Loud;
        } else if (client && !text.data && name == "stop") {
            plan.delivery = Delivery::Stop;
        } else if (client && !text.data && name == "stop_all") {
            plan.delivery = Delivery::StopAll;  // /stop all: a stop of every live session of the tab's AI
        } else if (client && !text.data && name == "take_queue" &&
                   (std::string_view(intent) == "Enter" || std::string_view(intent) == "Command+Enter")) {
            plan.delivery = Delivery::TakeQueue;
        } else if (client && !text.data && name == "nudge" &&
                   (std::string_view(intent) == "Enter" || std::string_view(intent) == "Command+Enter" ||
                    std::string_view(intent) == "Command+Shift+Enter")) {
            plan.nudge = true;      // feedback only: it sends nothing, and a delivery may follow it
        } else if (client && !text.data && name == "interrupt" &&
                   (std::string_view(intent) == "Command+Enter" || std::string_view(intent) == "Command+Shift+Enter")) {
            plan.interrupt = true;  // after the release: take the queue at once (the full send)
        } else if (client && !text.data && name == "help" && prJsonCount(d, 0) == 1) {
            plan.delivery = Delivery::Help;     // the help sheet over the whole window (help_sheet.h)
        } else if (client && !text.data && name == "load" && prJsonCount(d, 0) == 1) {
            plan.delivery = Delivery::Load;     // the Load modal, as Command-L opens it (view.cpp openArchivedSessions)
        } else if (client && name == "new_session" && prJsonCount(d, 0) == 1 && (!text.data || text.size <= 1024)) {
            plan.delivery = Delivery::NewSession;   // /new [name]: Command-N's session, named as /name names it
            if (text.data) plan.text.emplace(text.data, text.size);
        } else if (client && !text.data && name == "open_terminal" && prJsonCount(d, 0) == 1) {
            plan.delivery = Delivery::OpenTerminal; // /terminal: Command-T's terminal tab
        } else if (client && !text.data && name == "close" && prJsonCount(d, 0) == 1) {
            plan.delivery = Delivery::Close;        // /close: Command-W's close, never asking (view.cpp closeShownSession)
        } else if (client && !text.data && name == "quit") {
            plan.delivery = Delivery::Quit;
        } else if (client && !text.data && name == "close_session" && sendKey(intent)) {
            plan.delivery = Delivery::CloseSession;
        } else if (client && !text.data && (name == "hold" || name == "release")) {
            plan.delivery = name == "hold" ? Delivery::Hold : Delivery::Release;
        } else if (name == "send" || name == "queue") {
            plan.delivery = name == "send" ? Delivery::Send : Delivery::Queue;
            if (text.data)
                plan.text.emplace(text.data, text.size);
        } else {
            why = "unsupported command or text length; see docs/policy.md";
            return false;
        }
    }
    out = std::move(plan);
    return true;
}

std::string noticeText(Host& host, const std::string& path, const std::string& kind,
        const std::map<std::string, std::string>& fields) {
    std::unique_ptr<PrJsonWriter, decltype(&prJsonWriterDestroy)> w(prJsonWriterCreate(), prJsonWriterDestroy);
    prJsonWriterBeginObject(w.get());
    prJsonWriterKey(w.get(), pr("kind"));
    prJsonWriterString(w.get(), pr(kind));
    for (const auto& [key, value] : fields) {
        prJsonWriterKey(w.get(), pr(key));
        prJsonWriterString(w.get(), pr(value));
    }
    prJsonWriterEndObject(w.get());
    const auto context = prJsonWriterText(w.get());
    std::string why;
    const auto answer = host.decide(path, "app.notice", std::string(context.data, context.size), why);
    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> doc(prJsonCreate(), prJsonDestroy);
    if (!why.empty()) return "Notice policy: " + why;
    if (!prJsonParse(doc.get(), pr(answer), nullptr) || prJsonKind(doc.get(), 0) != PrJsonKind_String)
        return "Notice policy must return text. Check the app.notice handler in server/conversation.star.";
    const auto text = prJsonString(doc.get(), 0);
    if (text.size > 32768) return "Notice policy returned more than 32 KiB. Shorten the app.notice reply.";
    return std::string(text.data, text.size);
}

int longTurnSeconds(Host& host, const std::string& path) {
    std::string why;
    const auto answer = host.decide(path, "long_turn_seconds", "{}", why);
    int seconds = 0;
    const auto end = answer.data() + answer.size();
    const auto parsed = std::from_chars(answer.data(), end, seconds);
    if (!why.empty() || parsed.ec != std::errc() || parsed.ptr != end || seconds < 0 || seconds > 86400)
        return kDefaultLongTurnSeconds;
    return seconds;
}

int creditsReuseSeconds(Host& host, const std::string& path) {
    std::string why;
    const auto answer = host.decide(path, "credits_reuse_seconds", "{}", why);
    int seconds = 0;
    const auto end = answer.data() + answer.size();
    const auto parsed = std::from_chars(answer.data(), end, seconds);
    if (!why.empty() || parsed.ec != std::errc() || parsed.ptr != end || seconds < 0 || seconds > 86400)
        return kDefaultCreditsReuseSeconds;
    return seconds;
}

std::string serverLimitsJson(Host& host, const std::string& path, std::string& why) {
    return host.decide(path, "server_limits", "{}", why);
}

HarnessUpdates harnessUpdates(Host& host, const std::string& path, std::string& why) {
    HarnessUpdates out;
    why.clear();
    const auto answer = host.decide(path, "harness_updates", "{}", why);
    if (!why.empty()) return out;
    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> doc(prJsonCreate(), prJsonDestroy);
    auto* d = doc.get();
    if (!prJsonParse(d, pr(answer), nullptr) || prJsonKind(d, 0) != PrJsonKind_Object) {
        why = "harness_updates must return {every_seconds, pins}";
        return out;
    }
    const auto every = prJsonMember(d, 0, pr("every_seconds"));
    if (every != kPrJsonMissing) {
        const double n = prJsonNumber(d, every, -1);
        if (prJsonKind(d, every) == PrJsonKind_Number && n >= 0 && n <= 366.0 * 86400 && n == std::floor(n))
            out.everySeconds = static_cast<std::uint64_t>(n);
        else why = "harness_updates' every_seconds must be a whole number of seconds from 0 to a year";
    }
    const auto pins = prJsonMember(d, 0, pr("pins"));
    if (pins != kPrJsonMissing && prJsonKind(d, pins) == PrJsonKind_Object) {
        for (PrJsonValueIndex k = prJsonFirst(d, pins); k != kPrJsonMissing; k = prJsonAfter(d, pins, k)) {
            const auto key = prJsonString(d, k);
            const auto v = prJsonMember(d, pins, key);
            if (v == kPrJsonMissing || prJsonKind(d, v) != PrJsonKind_String) {
                why = "each of harness_updates' pins must name a version as text, as {\"claude\": \"2.1.333\"}";
                continue;
            }
            const auto text = prJsonString(d, v);
            out.pins[std::string(key.data, key.size)] = std::string(text.data, text.size);
        }
    } else if (pins != kPrJsonMissing) {
        why = "harness_updates' pins must be an object of harness to version";
    }
    return out;
}

MergeSettings mergeSettings(Host& host, const std::string& path, std::string& why) {
    MergeSettings out;
    why.clear();
    const auto answer = host.decide(path, "merge", "{}", why);
    if (!why.empty()) return out;
    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> doc(prJsonCreate(), prJsonDestroy);
    auto* d = doc.get();
    if (!prJsonParse(d, pr(answer), nullptr) || prJsonKind(d, 0) != PrJsonKind_Object) {
        why = "merge must return {ranking, input_bytes}";
        return out;
    }
    const auto bytes = prJsonMember(d, 0, pr("input_bytes"));
    if (bytes != kPrJsonMissing) {
        const double n = prJsonNumber(d, bytes, -1);
        if (prJsonKind(d, bytes) == PrJsonKind_Number && n >= 4096 && n <= 900000 && n == std::floor(n))
            out.inputBytes = static_cast<std::uint64_t>(n);
        else why = "merge's input_bytes must be a whole number of bytes from 4096 to 900000";
    }
    const auto strings = [&](PrJsonValueIndex list, std::vector<std::string>& into) {
        if (list == kPrJsonMissing || prJsonKind(d, list) != PrJsonKind_Array) return false;
        for (std::uint32_t i = 0; i < prJsonCount(d, list); ++i) {
            const auto item = prJsonElement(d, list, i);
            const auto text = prJsonString(d, item);
            if (prJsonKind(d, item) != PrJsonKind_String || text.size == 0 || text.size > 128) return false;
            into.emplace_back(text.data, text.size);
        }
        return !into.empty();
    };
    const auto ranking = prJsonMember(d, 0, pr("ranking"));
    if (ranking != kPrJsonMissing && prJsonKind(d, ranking) == PrJsonKind_Object) {
        for (PrJsonValueIndex k = prJsonFirst(d, ranking); k != kPrJsonMissing; k = prJsonAfter(d, ranking, k)) {
            const auto key = prJsonString(d, k);
            const auto v = prJsonMember(d, ranking, key);
            MergeRanking r;
            if (v == kPrJsonMissing || prJsonKind(d, v) != PrJsonKind_Object ||
                    !strings(prJsonMember(d, v, pr("models")), r.models) ||
                    !strings(prJsonMember(d, v, pr("efforts")), r.efforts)) {
                why = "merge's ranking of " + std::string(key.data, key.size) + " must be {\"models\": [patterns, "
                      "lowest first], \"efforts\": [levels, lowest first]}";
                continue;
            }
            const auto variants = prJsonMember(d, v, pr("variants"));
            if (variants != kPrJsonMissing && !strings(variants, r.variants)) {
                why = "merge's ranking of " + std::string(key.data, key.size) + ": variants must be a list of substrings";
                continue;
            }
            for (const auto& [field, into] : {std::pair{"default_model", &r.defaultModel},
                                             std::pair{"default_effort", &r.defaultEffort}}) {
                const auto f = prJsonMember(d, v, pr(field));
                if (f == kPrJsonMissing) continue;
                const auto t = prJsonString(d, f);
                if (prJsonKind(d, f) != PrJsonKind_String || t.size == 0 || t.size > 128) {
                    why = "merge's ranking of " + std::string(key.data, key.size) + ": " + field + " must be a name";
                    continue;
                }
                into->assign(t.data, t.size);
            }
            out.ranking[std::string(key.data, key.size)] = std::move(r);
        }
    } else if (ranking != kPrJsonMissing) {
        why = "merge's ranking must be an object of harness to {models, efforts}";
    }
    return out;
}

bool takeQueue(Host& host, const std::string& path, bool turnOpen, std::size_t queued, std::string& join,
    std::string& why) {
    join.clear();
    why.clear();
    std::unique_ptr<PrJsonWriter, decltype(&prJsonWriterDestroy)> w(prJsonWriterCreate(), prJsonWriterDestroy);
    prJsonWriterBeginObject(w.get());
    prJsonWriterKey(w.get(), pr("turn_open"));
    prJsonWriterBool(w.get(), turnOpen);
    prJsonWriterKey(w.get(), pr("queued"));
    prJsonWriterNumber(w.get(), static_cast<double>(queued));
    prJsonWriterEndObject(w.get());
    const auto ctx = prJsonWriterText(w.get());
    const auto answer = host.decide(path, "take_queue", std::string(ctx.data, ctx.size), why);
    if (!why.empty())
        return false;
    if (answer == "null")
        return false;
    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> doc(prJsonCreate(), prJsonDestroy);
    auto* d = doc.get();
    if (prJsonParse(d, pr(answer), nullptr) && prJsonKind(d, 0) == PrJsonKind_Object && prJsonCount(d, 0) == 1) {
        const auto value = prJsonString(d, prJsonMember(d, 0, pr("join")));
        if (value.data && value.size <= 64) {
            join.assign(value.data, value.size);
            return true;
        }
    }
    why = "take_queue must return None or {\"join\": <text of at most 64 bytes>}; see docs/policy.md";
    return false;
}

int textZoom(Host& host, const std::string& path, int current, int delta, int low, int high) {
    const auto context = "{\"current\":" + std::to_string(current) + ",\"delta\":" + std::to_string(delta) +
        ",\"min\":" + std::to_string(low) + ",\"max\":" + std::to_string(high) + "}";
    std::string why;
    const auto answer = host.decide(path, "text_zoom", context, why);
    int next = 0;
    const auto end = answer.data() + answer.size();
    const auto parsed = std::from_chars(answer.data(), end, next);
    if (parsed.ec == std::errc{} && parsed.ptr == end && next >= low && next <= high)
        return next;
    std::fprintf(stderr, "nexus: text_zoom: %s. Check client.star and apply it again.\n",
        why.empty() ? "return an integer in the supplied range" : why.c_str());
    return current;
}

namespace {

std::string limitContext(const std::string& aiName, const std::string& account, const std::string& model) {
    std::unique_ptr<PrJsonWriter, decltype(&prJsonWriterDestroy)> w(prJsonWriterCreate(), prJsonWriterDestroy);
    prJsonWriterBeginObject(w.get());
    auto field = [&](const char* key, const std::string& value) {
        prJsonWriterKey(w.get(), pr(key));
        prJsonWriterString(w.get(), pr(value));
    };
    field("ai", aiName);
    field("account", account);
    field("model", model);
    prJsonWriterEndObject(w.get());
    const auto context = prJsonWriterText(w.get());
    return std::string(context.data, context.size);
}

} // namespace

bool switchModelAfterLimit(Host& host, const std::string& path, const std::string& aiName,
    const std::string& account, const std::string& model) {
    std::string why;
    const auto answer = host.decide(path, "switch_model_after_limit", limitContext(aiName, account, model), why);
    return why.empty() && answer == "true";
}

std::string modelAfterLimit(Host& host, const std::string& path, const std::string& aiName,
    const std::string& account, const std::string& model) {
    std::unique_ptr<PrJsonWriter, decltype(&prJsonWriterDestroy)> w(prJsonWriterCreate(), prJsonWriterDestroy);
    prJsonWriterBeginObject(w.get());
    auto field = [&](const char* key, const std::string& value) {
        prJsonWriterKey(w.get(), pr(key));
        prJsonWriterString(w.get(), pr(value));
    };
    field("ai", aiName);
    field("account", account);
    field("model", model);
    prJsonWriterEndObject(w.get());
    const auto context = prJsonWriterText(w.get());
    std::string why;
    const auto answer = host.decide(path, "model_after_limit", std::string(context.data, context.size), why);
    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> doc(prJsonCreate(), prJsonDestroy);
    if (!why.empty() || !prJsonParse(doc.get(), pr(answer), nullptr) || prJsonKind(doc.get(), 0) != PrJsonKind_String)
        return {};
    const auto value = prJsonString(doc.get(), 0);
    return std::string(value.data, value.size);
}

std::string accountCommand(Host& host, const std::string& path, const std::string& current,
    const std::vector<std::string>& linked, const std::string& command, std::string& why) {
    std::unique_ptr<PrJsonWriter, decltype(&prJsonWriterDestroy)> w(prJsonWriterCreate(), prJsonWriterDestroy);
    prJsonWriterBeginObject(w.get());
    prJsonWriterKey(w.get(), pr("current"));
    prJsonWriterString(w.get(), pr(current));
    strings(w.get(), "linked", linked);
    prJsonWriterKey(w.get(), pr("command"));
    prJsonWriterString(w.get(), pr(command));
    prJsonWriterEndObject(w.get());
    const auto ctx = prJsonWriterText(w.get());
    const auto answer = host.decide(path, "account_command", std::string(ctx.data, ctx.size), why);
    if (!why.empty()) return {};
    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> doc(prJsonCreate(), prJsonDestroy);
    if (prJsonParse(doc.get(), pr(answer), nullptr)) {
        const auto value = prJsonString(doc.get(), 0);
        if (value.data) {
            const std::string selected(value.data, value.size);
            if (std::find(linked.begin(), linked.end(), selected) != linked.end())
                return selected;
        }
    }
    why = "account_command must return one of the AI's linked accounts";
    return {};
}

std::string accountAfterLimit(Host& host, const std::string& path, const std::string& current,
    const std::vector<std::string>& linked, const std::vector<std::string>& eligible, std::string& why) {
    std::unique_ptr<PrJsonWriter, decltype(&prJsonWriterDestroy)> w(prJsonWriterCreate(), prJsonWriterDestroy);
    prJsonWriterBeginObject(w.get());
    prJsonWriterKey(w.get(), pr("current"));
    prJsonWriterString(w.get(), pr(current));
    strings(w.get(), "linked", linked);
    strings(w.get(), "eligible", eligible);
    prJsonWriterEndObject(w.get());
    const auto ctx = prJsonWriterText(w.get());
    const auto answer = host.decide(path, "account_after_limit", std::string(ctx.data, ctx.size), why);
    if (!why.empty() || answer == "null")
        return {};
    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> doc(prJsonCreate(), prJsonDestroy);
    if (prJsonParse(doc.get(), pr(answer), nullptr) && prJsonKind(doc.get(), 0) == PrJsonKind_String) {
        const auto value = prJsonString(doc.get(), 0);
        const std::string selected(value.data, value.size);
        if (std::find(eligible.begin(), eligible.end(), selected) != eligible.end())
            return selected;
    }
    why = "account_after_limit must return one of the eligible accounts or None";
    return {};
}

} // namespace nexus::policy

namespace nexus::policy {
namespace {
std::string foldCase(std::string_view s) {
#if defined(__APPLE__)
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
#else
    return std::string(s);
#endif
}

bool under(const std::string& path, const std::string& root) {
    const std::string p = foldCase(path);
    const std::string r = foldCase(root);
    return p == r || (p.size() > r.size() && p.compare(0, r.size(), r) == 0 && (r == "/" || p[r.size()] == '/'));
}

bool plain(const std::string& path) {
    if (path.size() < 2 || path[0] != '/' || path.back() == '/') return false;
    std::size_t start = 1;
    while (start <= path.size()) {
        const auto end = std::min(path.find('/', start), path.size());
        const auto part = std::string_view(path).substr(start, end - start);
        if (part.empty() || part == "." || part == "..") return false;
        start = end + 1;
    }
    return true;
}

std::string canonicalOrPlain(const std::string& path) {
#ifdef _WIN32
    std::string s = std::filesystem::path(path).lexically_normal().generic_string();
#else
    std::error_code ec;
    std::filesystem::path p = std::filesystem::weakly_canonical(path, ec);
    if (ec) p = std::filesystem::path(path).lexically_normal();
    std::string s = p.string();
#endif
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    return s;
}
} // namespace

std::vector<std::string> wallFloor(const std::vector<std::string>& paths, const std::string& home,
    std::vector<std::string>* dropped, bool forWrite) {
    std::vector<std::string> kept;
    const bool homeOK = plain(home);
    const std::string realHome = homeOK ? canonicalOrPlain(home) : std::string();
    auto floorViolated = [forWrite](const std::string& p, const std::string& h) {
        const std::string builds = h + "/.nexus/server/builds";
        const std::string harness = h + "/.nexus/server/harness";
        // nova-bus's settings: its mark there says its caller is nexus-server, so no AI's wall reaches or holds them.
        const std::string bus = h + "/.config/nova-bus";
        const bool nexus = under(p, h + "/.nexus");
        const bool allowedNexus = (!forWrite && under(p, builds) && !under(builds, p)) || under(p, harness);
        return under(h, p) || under(p, h + "/.ssh") || (nexus && !allowedNexus) || under(p, bus) || under(bus, p);
    };
    for (const auto& path : paths) {
        bool bad = !homeOK || !plain(path) || path.find(':') != std::string::npos || floorViolated(path, home);
        if (!bad) {
            const std::string realPath = canonicalOrPlain(path);
            if (!plain(realPath) || floorViolated(realPath, home) ||
                (!realHome.empty() && floorViolated(realPath, realHome)))
                bad = true;
        }
        if (bad) {
            if (dropped) dropped->push_back(path);
        } else if (std::find(kept.begin(), kept.end(), path) == kept.end()) {
            kept.push_back(path);
        }
    }
    return kept;
}

std::string joinWall(const std::vector<std::string>& paths) {
    std::string out;
    for (const auto& path : paths) {
        if (!out.empty()) out += ':';
        out += path;
    }
    return out;
}

std::string aiWritersList(const std::vector<std::string>& writers, std::vector<std::string>* left) {
    std::vector<std::string> kept;
    for (const std::string& w : writers) {
        if (w.empty()) continue;
        if (w[0] != '/' || w.find(':') != std::string::npos) {
            if (left != nullptr)
                left->push_back(w + " is not a plain absolute path (':' separates " + kAIWritersVariable + "), so the "
                    "launcher and the driver do not know it as a directory an AI writes; the server's own check still does");
            continue;
        }
        if (std::find(kept.begin(), kept.end(), w) == kept.end()) kept.push_back(w);
    }
    return joinWall(kept);
}

ProcessWall processWall(Host& host, const std::string& path, const WallContext& context, std::string& why) {
    std::unique_ptr<PrJsonWriter, decltype(&prJsonWriterDestroy)> w(prJsonWriterCreate(), prJsonWriterDestroy);
    prJsonWriterBeginObject(w.get());
    prJsonWriterKey(w.get(), pr("home"));
    prJsonWriterString(w.get(), pr(context.home));
    strings(w.get(), "ai_dirs", context.aiDirs);
    strings(w.get(), "temp", context.temp);
    strings(w.get(), "install", context.install);
    strings(w.get(), "harness_state", context.harnessState);
    prJsonWriterEndObject(w.get());
    const auto ctx = prJsonWriterText(w.get());
    const auto answer = host.decide(path, "process_wall", std::string(ctx.data, ctx.size), why);
    if (!why.empty()) return {};
    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> doc(prJsonCreate(), prJsonDestroy);
    auto* d = doc.get();
    if (!prJsonParse(d, pr(answer), nullptr) || prJsonKind(d, 0) != PrJsonKind_Object) {
        why = "process_wall must return {read, write, harness}: lists of absolute directories";
        return {};
    }
    ProcessWall wall;
    const std::pair<const char*, std::vector<std::string>*> lists[] = {
        {"read", &wall.read}, {"write", &wall.write}, {"harness", &wall.harness}};
    for (const auto& [key, out] : lists) {
        const auto list = prJsonMember(d, 0, pr(key));
        if (list == kPrJsonMissing || prJsonKind(d, list) != PrJsonKind_Array) {
            why = std::string("process_wall must return a list of directories as ") + key;
            return {};
        }
        std::vector<std::string> raw;
        for (uint32_t i = 0; i < prJsonCount(d, list); ++i) {
            const auto item = prJsonElement(d, list, i);
            const auto text = prJsonString(d, item);
            if (prJsonKind(d, item) != PrJsonKind_String) {
                why = std::string("process_wall's ") + key + " must hold strings only";
                return {};
            }
            raw.emplace_back(text.data, text.size);
        }
        std::vector<std::string> dropped;
        *out = wallFloor(raw, context.home, &dropped, std::string_view(key) == "write");
        for (const auto& p : dropped)
            std::fprintf(stderr, "nexus-server: the process wall leaves out %s (%s): no policy grants the root, the "
                "home directory or above it, ~/.ssh, ~/.config/nova-bus, or ~/.nexus but its builds and harness state\n", p.c_str(), key);
    }
    // Every write is readable.
    for (const auto& p : wall.write)
        if (std::find(wall.read.begin(), wall.read.end(), p) == wall.read.end()) wall.read.push_back(p);
    return wall;
}

std::string aiTemp(const std::string& tmpRoot, const std::string& cwd) {
    if (tmpRoot.empty() || tmpRoot[0] != '/' || cwd.empty() || cwd[0] != '/') return {};
    std::uint32_t h = 2166136261u;      // FNV-1a over the directory as given: one AI, one directory
    for (const unsigned char c : cwd) h = (h ^ c) * 16777619u;
    std::string name;
    for (const char c : std::filesystem::path(cwd).filename().string())
        if (name.size() < 32) name += (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.') ? c : '_';
    char hex[9];
    std::snprintf(hex, sizeof hex, "%08x", h);
    std::string root = tmpRoot;
    while (root.size() > 1 && root.back() == '/') root.pop_back();
    return root + "/nexus-ai-" + (name.empty() ? "ai" : name) + "-" + hex;
}

std::string configuredDirRefusal(const std::string& path, const std::vector<std::string>& roots, const std::string& home,
    const std::vector<std::string>& writers, bool forWrite) {
    if (!plain(path) || path.find(':') != std::string::npos) return "is not a plain absolute path";
#ifdef _WIN32
    (void)roots, (void)home, (void)writers, (void)forWrite;
    return "is not granted: the server's walls are POSIX ones";
#else
    std::error_code ec;
    const std::filesystem::path real = std::filesystem::canonical(path, ec);
    if (ec || !std::filesystem::is_directory(real, ec) || ec) return "is not an existing directory";
    if (real.string() != path)
        return "is not its own real path (it resolves to " + real.string() + "): a link in it would grant whatever it "
            "names; name the directory itself, by its real path";
    if (forWrite) {
        struct stat st {};
        if (::lstat(path.c_str(), &st) != 0 || st.st_uid != ::getuid())
            return "belongs to another user, and the wall grants to write only a directory of the person nexus runs as";
    }
    if (!plain(home)) return "has no home directory to be checked against";
    for (const std::string& h : {home, canonicalOrPlain(home)}) {
        if (under(h, path)) return "is the home directory or holds it";
        for (const char* store : kWallFloorStores) {
            const std::string place = h + "/" + store;
            if (under(path, place) || under(place, path))
                return std::string("is, holds or is inside ~/") + store + ", which no AI's wall reaches";
        }
    }
    if (wallFloor({path}, home, nullptr, forWrite).empty()) return "is on the wall's floor";
    if (!std::any_of(roots.begin(), roots.end(), [&](const std::string& r) {
            return under(path, r) || under(path, canonicalOrPlain(r));
        }))
        return "is outside the process wall";
    for (const std::string& w : writers) {
        if (!plain(w)) continue;
        for (const std::string& form : {w, canonicalOrPlain(w)})
            if (foldCase(form) != foldCase(path) && under(path, form))
                return "is inside " + form + ", a directory an AI writes, which could rename it and put a link in its "
                    "place; give a directory no AI writes the parent of";
    }
    return {};
#endif
}

ProcessWall limitedWall(const ProcessWall& wall, const std::vector<std::string>& argv,
    const std::vector<std::string>& temp, const std::string& home, const std::vector<std::string>& writers,
    std::vector<std::string>* refused) {
    // Every driver but the admin's, limited or not (owner, 2026-11-30: writes are "the AI's own work dir plus tmp,
    // for every AI"): never every AI's directory, which only the server's own wall holds. The admin (--no-sandbox)
    // keeps the whole wall, by design (owner, 2026-11-30: the admin "should be unlimited (by design, he is the admin)").
    if (std::find(argv.begin(), argv.end(), "--no-sandbox") != argv.end()) return wall;
    std::string cwd;
    std::vector<std::string> writeDirs, readDirs, keepOuts;
    for (std::size_t i = 1; i + 1 < argv.size(); ++i) {
        const std::string& flag = argv[i];
        const std::string& value = argv[i + 1];
        if (flag == "--cwd") cwd = value;
        else if (flag == "--write-dir") writeDirs.push_back(value);
        else if (flag == "--read-dir") readDirs.push_back(value);
        else if (flag == "--keep-out") keepOuts.push_back(value);
        else continue;
        ++i;
    }
    auto grants = [](const std::vector<std::string>& roots, const std::string& path) {
        return plain(path) && std::any_of(roots.begin(), roots.end(), [&](const std::string& r) { return under(path, r); });
    };
    auto add = [](std::vector<std::string>& list, const std::string& path) {
        if (std::find(list.begin(), list.end(), path) == list.end()) list.push_back(path);
    };
    ProcessWall out;
    out.harness = wall.harness;
    if (grants(wall.write, cwd)) add(out.write, cwd);
    // An AI's configured directories (ais.json writable_dirs and readable_dirs) are named by the server and resolved by
    // every layer under it, so each must be its own real path, off the floor and inside no other AI's writes
    // (configuredDirRefusal): else a link put in its place would be what is granted.
    auto configured = [&](const std::vector<std::string>& roots, const std::string& d, bool forWrite) {
        const std::string why = configuredDirRefusal(d, roots, home, writers, forWrite);
        if (why.empty()) return true;
        if (refused) refused->push_back(std::string(forWrite ? "--write-dir " : "--read-dir ") + d + " " + why);
        return false;
    };
    for (const auto& d : writeDirs)
        if (configured(wall.write, d, true)) add(out.write, d);
    for (const auto& t : temp)
        if (grants(wall.write, t)) add(out.write, t);
    for (const auto& r : wall.read)
        if (std::find(wall.write.begin(), wall.write.end(), r) == wall.write.end()) add(out.read, r);
    for (const auto& d : readDirs)
        if (configured(wall.read, d, false)) add(out.read, d);
    for (const auto& w : out.write) add(out.read, w);
    for (const auto& k : keepOuts)
        if (plain(k)) add(out.deny, k);
    return out;
}

std::vector<std::string> withoutRefusedDirs(const std::vector<std::string>& argv, const std::vector<std::string>& refused) {
    std::vector<std::string> kept;
    for (std::size_t i = 0; i < argv.size(); ++i) {
        if (i > 0 && i + 1 < argv.size() && (argv[i] == "--read-dir" || argv[i] == "--write-dir")) {
            const std::string named = argv[i] + " " + argv[i + 1] + " ";
            if (std::any_of(refused.begin(), refused.end(), [&](const std::string& r) { return r.rfind(named, 0) == 0; })) {
                ++i;
                continue;
            }
        }
        kept.push_back(argv[i]);
    }
    return kept;
}

std::string workDirRefusal(const std::vector<std::string>& argv, const std::string& home) {
    std::string cwd;
    for (std::size_t i = 1; i < argv.size(); ++i) {
        if (argv[i] == "--no-sandbox") return {};
        if (argv[i] == "--cwd" && i + 1 < argv.size()) cwd = argv[i + 1];
    }
    if (cwd.empty() || cwd[0] != '/' || home.empty() || home[0] != '/') return {};
    // As the file system has it: a link, a trailing slash or a .. part does not hide the home directory.
    auto real = [](const std::string& path) {
#ifdef _WIN32
        // The server's paths are POSIX ones, and the server never runs on Windows (it runs in WSL2 there), so they are
        // not this file system's: taken as written, as Windows would make "/Users/u" a drive's "C:\\Users\\u".
        std::string s = std::filesystem::path(path).lexically_normal().generic_string();
#else
        std::error_code ec;
        std::filesystem::path p = std::filesystem::weakly_canonical(path, ec);
        if (ec) p = std::filesystem::path(path).lexically_normal();
        std::string s = p.string();
#endif
        while (s.size() > 1 && s.back() == '/') s.pop_back();
        return s;
    };
    if (!under(real(home), real(cwd))) return {};
    return "its directory, " + cwd + ", is the home directory or holds it, and an AI that is not the admin works in a "
        "directory of its own: give it one (an instance in ais.json with its own \"dir\", such as " + home +
        "/NexusWorkspaces/<name>) and start it again";
}

bool isOwnRealPath(const std::string& named, const std::string& real, bool mac) {
    if (real == named) return true;
    if (!mac) return false;
    auto lower = [](std::string s) {
        for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    };
    std::string aliased = named;
    for (const char* alias : {"/tmp", "/var", "/etc"}) {
        const std::string a(alias);
        if (named == a || named.compare(0, a.size() + 1, a + "/") == 0) aliased = "/private" + named;
    }
    return lower(real) == lower(named) || lower(real) == lower(aliased);
}

#ifndef _WIN32
bool caseLinkIn(const std::string& named, const std::string& real) {
    std::string aliased = named;
    for (const char* alias : {"/tmp", "/var", "/etc"}) {
        const std::string a(alias);
        if ((named == a || named.compare(0, a.size() + 1, a + "/") == 0) && real.rfind("/private/", 0) == 0)
            aliased = "/private" + named;
    }
    auto parts = [](const std::string& p) {
        std::vector<std::string> out;
        std::size_t at = 0;
        while (at <= p.size()) {
            const std::size_t end = p.find('/', at);
            out.push_back(p.substr(at, end == std::string::npos ? std::string::npos : end - at));
            if (end == std::string::npos) break;
            at = end + 1;
        }
        return out;
    };
    const std::vector<std::string> a = parts(aliased), b = parts(real);
    if (a.size() != b.size()) return true;
    std::string prefix;
    for (std::size_t i = 1; i < a.size(); ++i) {
        prefix += "/" + a[i];
        struct stat st {};
        if (::lstat(prefix.c_str(), &st) != 0 || S_ISLNK(st.st_mode)) return true;
    }
    return false;
}
#endif

std::string grantRootRefusal(const std::string& path, unsigned owner, bool* missing) {
    if (missing != nullptr) *missing = false;
    if (!plain(path)) return "is not a plain absolute path";
#ifdef _WIN32
    // The server's paths are POSIX ones and the server never runs on Windows (workDirRefusal): nothing is looked at.
    (void)owner;
    if (missing != nullptr) *missing = true;
    return {};
#else
    struct stat st {};
    if (::lstat(path.c_str(), &st) != 0) {
        if (errno == ENOENT || errno == ENOTDIR) {
            if (missing != nullptr) *missing = true;
            return {};
        }
        return std::string("cannot be looked at (") + std::strerror(errno) + ")";
    }
    std::error_code ec;
    const std::filesystem::path real = std::filesystem::canonical(path, ec);
    if (S_ISLNK(st.st_mode))
        return "is a symbolic link (to " + (ec ? std::string("nothing that is there") : real.string()) + ")";
    if (!S_ISDIR(st.st_mode)) return "is not a directory";
    if (st.st_uid != owner)
        return "belongs to another user (uid " + std::to_string(st.st_uid) + "), not the person nexus runs as";
    if (ec) return "does not resolve (" + ec.message() + ")";
#if defined(__APPLE__)
    const bool mac = true;
#else
    const bool mac = false;
#endif
    if (!isOwnRealPath(path, real.string(), mac) || (real.string() != path && caseLinkIn(path, real.string())))
        return "is not its own real path (it is " + real.string() + ": a link stands in its path)";
    return {};
#endif
}

std::string grantRootsRefusal(const std::vector<std::string>& argv, unsigned owner) {
    std::string cwd, memory;
    for (std::size_t i = 1; i < argv.size(); ++i) {
        if (argv[i] == "--no-sandbox") return {};
        if (argv[i] == "--cwd" && i + 1 < argv.size()) cwd = argv[i + 1];
        if (argv[i] == "--memory-dir" && i + 1 < argv.size()) memory = argv[i + 1];
    }
    const std::string rule = ". The wall grants a directory only as itself, owned by the person nexus runs as, and never "
        "what a link names: put the directory itself at that name, or name the real directory as its ";
    if (!cwd.empty() && cwd[0] == '/')
        if (const std::string why = grantRootRefusal(cwd, owner); !why.empty())
            return "its directory, " + cwd + ", " + why + rule + "\"dir\" in ais.json, and start it again";
    if (!memory.empty() && memory[0] == '/')
        if (const std::string why = grantRootRefusal(memory, owner); !why.empty())
            return "its memory directory, " + memory + ", " + why + rule + "\"memory\" in ais.json, and start it again";
    return {};
}

ProcessWall adminKeptOut(const ProcessWall& wall, const std::vector<std::string>& argv,
    const std::vector<std::string>& adminDirs, const std::vector<std::string>& temp, const std::string& home) {
    std::string cwd;
    for (std::size_t i = 1; i < argv.size(); ++i) {
        if (argv[i] == "--no-sandbox") return wall;
        if (argv[i] == "--cwd" && i + 1 < argv.size()) cwd = argv[i + 1];
    }
    std::vector<std::string> admin;
    for (const auto& d : adminDirs)
        if (plain(d) && !under(home, d) && d != cwd) admin.push_back(d);
    if (admin.empty()) return wall;
    ProcessWall out = wall;
    out.write.clear();
    for (const auto& w : wall.write) {
        const bool isTemp = std::find(temp.begin(), temp.end(), w) != temp.end();
        const bool touches = std::any_of(admin.begin(), admin.end(), [&](const std::string& a) {
            return under(w, a) || under(a, w);
        });
        if (isTemp || w == cwd || !touches) out.write.push_back(w);
        else if (std::find(out.read.begin(), out.read.end(), w) == out.read.end()) out.read.push_back(w);
    }
    return out;
}

} // namespace nexus::policy
