#include "driver/protocol.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <type_traits>
#include <utility>

#include "pr/json.h"
#include "pr/utf8.h"

namespace nexus::driver {

namespace {

PrStringView pr(std::string_view s) {
    return PrStringView{s.data(), s.size()};
}

std::string_view view(PrStringView s) {
    return s.data != nullptr ? std::string_view(s.data, s.size) : std::string_view();
}

// Prax's JSON reader refuses ill-formed UTF-8 but reads an escaped lone surrogate as U+FFFD without an error, so a line
// is checked here before it is read (to say which byte is not UTF-8) and after (for the lone surrogate).

// The offset of the first byte of `text` that is not well-formed UTF-8 (a surrogate included), or npos. U+0000 is
// well-formed, and is left for the JSON reader to refuse.
std::size_t illFormedAt(std::string_view text) {
    const std::size_t valid = prUtf8Validate(pr(text));
    return valid == text.size() ? std::string_view::npos : valid;
}

// The offset of an escaped lone surrogate in `text`, which is JSON that Prax read, or npos.
std::size_t loneSurrogateAt(std::string_view text) {
    // The code unit of the \u escape at `at`, or 0 if there is none there.
    auto unit = [text](std::size_t at) {
        std::uint32_t u = 0;
        if (at + 6 <= text.size() && text[at] == '\\' && text[at + 1] == 'u')
            std::from_chars(text.data() + at + 2, text.data() + at + 6, u, 16);
        return u;
    };
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '\\')
            continue;
        const std::uint32_t u = unit(i);
        if (u >= 0xDC00 && u <= 0xDFFF)
            return i;
        if (u >= 0xD800 && u <= 0xDBFF) {
            const std::uint32_t low = unit(i + 6);
            if (low < 0xDC00 || low > 0xDFFF)
                return i;
            i += 6;
        }
        ++i;    // past the escaped character; a \u escape's hex digits hold no backslash
    }
    return std::string_view::npos;
}

// Whether `text` opens more arrays and objects at once than Prax's JSON reader takes.
bool nestedTooDeeply(std::string_view text) {
    int depth = 0;
    bool inString = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (inString) {
            if (c == '\\')
                ++i;
            else if (c == '"')
                inString = false;
        } else if (c == '"') {
            inString = true;
        } else if ((c == '[' || c == '{') && ++depth > kPrJsonMaxDepth) {
            return true;
        } else if (c == ']' || c == '}') {
            --depth;
        }
    }
    return false;
}

// Whether `text` holds a control character (C0, DEL, C1, U+0085 among them) or a line or paragraph separator.
bool breaksTheLine(std::string_view text) {
    std::size_t at = 0;
    while (at < text.size()) {
        std::uint32_t c = 0;
        at += prUtf8Decode(pr(text), at, &c);
        if (c < 0x20 || (c >= 0x7F && c <= 0x9F) || c == 0x2028 || c == 0x2029)
            return true;
    }
    return false;
}

// A session id: 1 to 256 bytes of printable ASCII without spaces, not starting with -, since it becomes a command-line
// argument.
bool isSessionId(std::string_view id) {
    return !id.empty() && id.size() <= 256 && id[0] != '-' &&
        std::all_of(id.begin(), id.end(), [](char c) { return c > 0x20 && c < 0x7F; });
}

// ---- Writing ----

class Writer {
public:
    Writer() : w_(prJsonWriterCreate()) { prJsonWriterBeginObject(w_); }
    ~Writer() { prJsonWriterDestroy(w_); }
    Writer(const Writer&) = delete;
    Writer& operator=(const Writer&) = delete;

    Writer& str(std::string_view key, std::string_view value) {
        prJsonWriterKey(w_, pr(key));
        prJsonWriterString(w_, pr(value));
        return *this;
    }
    Writer& num(std::string_view key, double value) {
        prJsonWriterKey(w_, pr(key));
        prJsonWriterNumber(w_, value);
        return *this;
    }
    Writer& turn(std::uint64_t turn) { return num("turn", double(turn)); }
    Writer& strings(std::string_view key, const std::vector<std::string>& values) {
        prJsonWriterKey(w_, pr(key));
        prJsonWriterBeginArray(w_);
        for (const std::string& v : values) {
            prJsonWriterString(w_, pr(v));
        }
        prJsonWriterEndArray(w_);
        return *this;
    }
    Writer& numbers(std::string_view key, const std::vector<std::uint64_t>& values) {
        prJsonWriterKey(w_, pr(key));
        prJsonWriterBeginArray(w_);
        for (const std::uint64_t v : values) {
            prJsonWriterNumber(w_, double(v));
        }
        prJsonWriterEndArray(w_);
        return *this;
    }
    Writer& boolean(std::string_view key, bool value) {
        prJsonWriterKey(w_, pr(key));
        prJsonWriterBool(w_, value);
        return *this;
    }
    Writer& begin(std::string_view key) {
        prJsonWriterKey(w_, pr(key));
        prJsonWriterBeginObject(w_);
        return *this;
    }
    Writer& end() {
        prJsonWriterEndObject(w_);
        return *this;
    }
    void fail(std::string why) {
        if (error_.empty())
            error_ = std::move(why);
    }

    Encoded finish() {
        prJsonWriterEndObject(w_);
        Encoded e;
        if (!error_.empty()) {
            e.error = "cannot encode the message: " + error_;
            return e;
        }
        const std::string_view text = view(prJsonWriterText(w_));
        if (text.size() > kMaxLineBytes) {
            e.error = "the message is " + std::to_string(text.size()) + " bytes, past the protocol's line limit of " +
                std::to_string(kMaxLineBytes) + "; shorten it (a prompt this long must be split or attached as a file)";
            return e;
        }
        e.line.reserve(text.size() + 1);
        e.line.append(text);
        e.line.push_back('\n');
        return e;
    }

private:
    PrJsonWriter* w_;
    std::string error_;
};

// The encoders write each field as it is; encode() then refuses what does not read back equal.

void refuseUnknown(Writer& w) {
    w.fail("an unknown kind is only ever read, never written");
}

struct ServerEncoder {
    Writer& w;
    void operator()(const Send& m) {
        w.str("kind", "send").turn(m.turn).str("prompt", m.prompt);
        if (m.wake) w.boolean("wake", true);
        if (m.goalCommand) w.boolean("goalCommand", true);
    }
    void operator()(const Stop& m) { w.str("kind", "stop").turn(m.turn); }
    void operator()(const Settings& m) {
        w.str("kind", "settings");
        if (!m.model.empty())
            w.str("model", m.model);
        if (!m.effort.empty())
            w.str("effort", m.effort);
    }
    void operator()(const ServerInfo& m) {
        w.str("kind", "server").strings("features", m.features);
        if (!m.fleetConfig.empty() && !m.fleetStore.empty()) {
            w.str("fleetConfig", m.fleetConfig);
            w.str("fleetStore", m.fleetStore);
            if (!m.fleetScope.empty()) w.str("fleetScope", m.fleetScope);
        }
        if (!m.vault.empty() && !m.vaultContext.empty()) {
            w.str("vault", m.vault);
            w.str("vaultContext", m.vaultContext);
        }
        if (!m.cairn.empty() && !m.cairnStore.empty()) {
            w.str("cairn", m.cairn);
            w.str("cairnStore", m.cairnStore);
            if (!m.cairnSession.empty()) w.str("cairnSession", m.cairnSession);
            if (!m.cairnPrevious.empty()) w.str("cairnPrevious", m.cairnPrevious);
        }
        if (!m.toolPrincipal.empty()) w.str("toolPrincipal", m.toolPrincipal);
        if (!m.toolkit.empty()) w.str("toolkit", m.toolkit);
        if (!m.sandbox.empty()) w.str("sandbox", m.sandbox);
        if (!m.reserve.empty() && !m.reserveContext.empty()) {
            w.str("reserve", m.reserve);
            w.str("reserveContext", m.reserveContext);
        }
        if (!m.roadmap.empty()) w.str("roadmap", m.roadmap);
        if (!m.sprint.empty() && !m.sprintServices.empty()) {
            w.str("sprint", m.sprint);
            w.str("sprintServices", m.sprintServices);
        }
        if (!m.nova.empty()) w.str("nova", m.nova);
        if (!m.source.empty()) {
            w.str("source", m.source);
            if (!m.build.empty()) w.str("build", m.build);
            if (!m.version.empty()) w.str("version", m.version);
        }
    }
    void operator()(const BusResult& m) {
        w.str("kind", "bus-result").str("nonce", m.nonce).str("receipt", m.receipt).str("error", m.error);
    }
    void operator()(const SecretAnswer& m) {
        w.str("kind", "secret").num("ask", double(m.ask)).str("outcome", m.stored ? "stored" : "refused");
        if (!m.stored || !m.reason.empty()) {
            w.str("reason", m.reason);
        }
    }
    void operator()(const Steer& m) {
        w.str("kind", "steer").turn(m.turn).num("id", double(m.id)).str("text", m.text);
        if (m.goalCommand) w.boolean("goalCommand", true);
        if (m.person) w.boolean("person", true);
    }
    void operator()(const FollowUp& m) {
        w.str("kind", "follow-up").turn(m.turn).num("id", double(m.id)).str("text", m.text);
    }
    void operator()(const Unknown&) { refuseUnknown(w); }
};

struct DriverEncoder {
    Writer& w;
    void operator()(const Hello& m) {
        w.str("kind", "hello").num("protocol", m.protocol).str("harness", m.harness);
        if (!m.features.empty()) {
            w.strings("features", m.features);
        }
    }
    void operator()(const Credential& m) {
        w.str("kind", "credential").str("billing", billingName(m.billing));
        if (!m.plan.empty())
            w.str("plan", m.plan);
    }
    void operator()(const Session& m) { w.str("kind", "session").str("id", m.id); }
    void operator()(const Text& m) {
        w.str("kind", "text").turn(m.turn).str("delta", m.delta);
        if (m.beforePrompt) w.boolean("beforePrompt", true);
    }
    void operator()(const TextEnd& m) { w.str("kind", "text-end").turn(m.turn); }
    void operator()(const Quota& m) {
        w.str("kind", "quota").num("minutes", m.minutes).num("used_percent", m.usedPercent);
        if (!m.model.empty()) w.str("model", m.model);
    }
    void operator()(const SessionUsage& m) {
        w.str("kind", "session-usage");
        count("context_used", m.contextUsed);
        count("context_window", m.contextWindow);
        count("input_tokens", m.inputTokens);
        count("output_tokens", m.outputTokens);
        count("cache_read_tokens", m.cacheReadTokens);
        count("cache_write_tokens", m.cacheWriteTokens);
        if (m.sessionCostUsd) w.num("session_cost_usd", *m.sessionCostUsd);
    }
    void operator()(const ChildAgents& m) {
        w.str("kind", "child-agents").num("count", m.count);
        if (!m.labels.empty()) w.strings("labels", m.labels);
        if (!m.models.empty()) w.strings("models", m.models);
        if (!m.efforts.empty()) w.strings("efforts", m.efforts);
    }
    void operator()(const Tool& m) { w.str("kind", "tool").turn(m.turn).str("name", m.name).str("summary", m.summary); }
    void operator()(const Done& m) {
        w.str("kind", "done").turn(m.turn).str("outcome", outcomeName(m.outcome));
        if (m.sessionCostUsd)
            w.num("session_cost_usd", *m.sessionCostUsd);
        if (m.usage) {
            w.begin("usage");
            count("input_tokens", m.usage->input);
            count("output_tokens", m.usage->output);
            count("cache_read_tokens", m.usage->cacheRead);
            count("cache_write_tokens", m.usage->cacheWrite);
            w.end();
        }
    }
    void operator()(const Error& m) {
        w.str("kind", "error").str("cause", m.cause).str("fix", m.fix);
        if (m.turn)
            w.turn(*m.turn);
        w.str("code", errorCodeName(m.code));
        if (m.resetsAt)
            w.num("resets_at", double(*m.resetsAt));
        if (!m.check.empty())
            w.str("check", m.check);
        if (!m.path.empty())
            w.str("path", m.path);
        if (!m.errnoName.empty())
            w.str("errno", m.errnoName);
        if (m.signal)
            w.num("signal", double(*m.signal));
        if (m.status)
            w.num("status", double(*m.status));
    }
    void operator()(const BusQuery& m) {
        w.str("kind", "bus-query").turn(m.turn).str("nonce", m.nonce).str("action", m.action);
        if (!m.to.empty()) w.str("to", m.to);
        if (!m.text.empty()) w.str("text", m.text);
        if (!m.id.empty()) w.str("id", m.id);
        if (!m.name.empty()) w.str("name", m.name);
        if (!m.attach.empty()) w.strings("attach", m.attach);
    }
    void operator()(const LedgerQuery& m) {
        w.str("kind", "ledger").turn(m.turn).str("nonce", m.nonce).str("action", m.action);
        if (!m.id.empty()) w.str("id", m.id);
        if (!m.what.empty()) w.str("what", m.what);
        if (!m.until.empty()) w.str("until", m.until);
        if (!m.howToStop.empty()) w.str("how_to_stop", m.howToStop);
        if (!m.state.empty()) w.str("state", m.state);
        if (!m.note.empty()) w.str("note", m.note);
    }
    void operator()(const MailCall& m) {
        w.str("kind", "mail").turn(m.turn).str("nonce", m.nonce).str("action", m.action);
        if (!m.folder.empty()) w.str("folder", m.folder);
        if (!m.uid.empty()) w.str("uid", m.uid);
        if (!m.to.empty()) w.strings("to", m.to);
        if (!m.subject.empty()) w.str("subject", m.subject);
        if (!m.body.empty()) w.str("body", m.body);
        if (m.limit) w.num("limit", double(*m.limit));
    }
    void operator()(const BskyCall& m) {
        w.str("kind", "bsky").turn(m.turn).str("nonce", m.nonce).str("action", m.action);
        if (!m.text.empty()) w.str("text", m.text);
        if (!m.uri.empty()) w.str("uri", m.uri);
        if (!m.cid.empty()) w.str("cid", m.cid);
        if (!m.actor.empty()) w.str("actor", m.actor);
        if (m.limit) w.num("limit", double(*m.limit));
    }
    void operator()(const BusSend& m) {
        w.str("kind", "bus-send").turn(m.turn).str("nonce", m.nonce).str("to", m.to).str("subject", m.subject)
            .str("body", m.body).str("reply_to", m.replyTo);
        if (!m.at.empty()) w.str("at", m.at);
        if (!m.in.empty()) w.str("in", m.in);
        if (!m.key.empty()) w.str("key", m.key);
        if (!m.every.empty()) w.str("every", m.every);
    }
    void operator()(const House& m) {
        w.str("kind", "house").turn(m.turn).str("nonce", m.nonce).str("action", m.action);
        for (const auto& [k, v] : {std::pair{"did", &m.did}, {"happened", &m.happened}, {"expected", &m.expected},
                 {"often", &m.often}, {"round", &m.round}, {"good", &m.good}, {"comfortable", &m.comfortable}, {"love", &m.love},
                 {"verb", &m.verb}, {"key", &m.key}, {"value", &m.value}, {"who", &m.who},
                 {"guild_id", &m.guildId}, {"channel_id", &m.channelId}, {"message_id", &m.messageId},
                 {"text", &m.text}, {"emoji", &m.emoji}})
            if (!v->empty()) w.str(k, *v);
        if (m.limit) w.num("limit", double(*m.limit));
    }
    void operator()(const AskSecret& m) {
        w.str("kind", "ask-secret").num("ask", double(m.ask)).str("account", m.account).str("what", m.what)
            .str("why", m.why);
        if (m.vault) w.boolean("vault", true);
    }
    void operator()(const Queue& m) {
        w.str("kind", "queue").turn(m.turn).numbers("steer", m.steer).numbers("follow_up", m.followUp);
    }
    void operator()(const Settled& m) { w.str("kind", "settled").turn(m.turn).boolean("aborted", m.aborted); }
    void operator()(const Wake& m) { w.str("kind", "wake").str("prompt", m.prompt); }
    void operator()(const Busy& m) { w.str("kind", "busy").boolean("busy", m.busy); }
    void operator()(const GoalReport& m) {
        w.str("kind", "goal").str("state", m.state);
        if (!m.text.empty()) w.str("text", m.text);
        if (!m.cause.empty()) w.str("cause", m.cause);
    }
    void operator()(const Compaction& m) {
        w.str("kind", "compaction").str("phase", m.start ? "start" : "end");
        if (!m.start)
            w.boolean("ok", m.ok);
    }
    void operator()(const SessionName& m) { w.str("kind", "name").str("text", m.text); }
    void operator()(const SessionOpen& m) {
        w.str("kind", "session-open").turn(m.turn).str("nonce", m.nonce).str("name", m.name).str("brief", m.brief);
    }
    void operator()(const Unknown&) { refuseUnknown(w); }

    void count(std::string_view key, const std::optional<std::uint64_t>& v) {
        if (v)
            w.num(key, double(*v));
    }
};

// ---- Reading ----

// The fields of one decoded object. Each getter records the first problem it meets; the decoder reads error() last.
class Fields {
public:
    Fields(const PrJson* doc, PrJsonValueIndex object, std::string_view kind)
        : doc_(doc), object_(object), kind_(kind) {}

    std::string str(std::string_view key, bool required, bool nonEmpty = false) {
        const PrJsonValueIndex v = member(key);
        if (v == kPrJsonMissing) {
            if (required)
                fail(std::string("has no \"") + std::string(key) + "\"");
            return {};
        }
        if (prJsonKind(doc_, v) != PrJsonKind_String) {
            fail(std::string("has \"") + std::string(key) + "\" that is not a string");
            return {};
        }
        std::string s(view(prJsonString(doc_, v)));
        if (nonEmpty && s.empty())
            fail(std::string("has an empty \"") + std::string(key) + "\"");
        return s;
    }

    // A number whose value (as a double) is a whole number from `lo` to `hi`, however it is written: Prax's reader
    // keeps the value, not the literal, so 1, 1.0 and 1e0 are alike.
    std::optional<std::uint64_t> integer(std::string_view key, bool required, std::uint64_t lo, std::uint64_t hi) {
        const PrJsonValueIndex v = member(key);
        if (v == kPrJsonMissing) {
            if (required)
                fail(std::string("has no \"") + std::string(key) + "\"");
            return std::nullopt;
        }
        const double d = prJsonNumber(doc_, v, -1);
        if (prJsonKind(doc_, v) != PrJsonKind_Number || d != std::floor(d) || d < double(lo) || d > double(hi)) {
            fail(std::string("has \"") + std::string(key) + "\" that is not a whole number from " + std::to_string(lo) +
                " to " + std::to_string(hi));
            return std::nullopt;
        }
        return std::uint64_t(d);
    }

    std::uint64_t turn(bool required = true) { return integer("turn", required, 1, kMaxTurn).value_or(0); }

    // An array of strings, every one of them read.
    std::vector<std::string> strings(std::string_view key, bool required) {
        std::vector<std::string> out;
        const PrJsonValueIndex v = member(key);
        if (v == kPrJsonMissing) {
            if (required) {
                fail(std::string("has no \"") + std::string(key) + "\"");
            }
            return out;
        }
        if (prJsonKind(doc_, v) != PrJsonKind_Array) {
            fail(std::string("has \"") + std::string(key) + "\" that is not an array of strings");
            return out;
        }
        for (PrJsonValueIndex e = prJsonFirst(doc_, v); e != kPrJsonMissing; e = prJsonAfter(doc_, v, e)) {
            if (prJsonKind(doc_, e) != PrJsonKind_String) {
                fail(std::string("has \"") + std::string(key) + "\" that is not an array of strings");
                return {};
            }
            out.emplace_back(view(prJsonString(doc_, e)));
        }
        return out;
    }

    // An optional array of strings read for display only: anything else under `key` reads as none, never a failure.
    std::vector<std::string> lenientStrings(std::string_view key) {
        std::vector<std::string> out;
        const PrJsonValueIndex v = member(key);
        if (v == kPrJsonMissing || prJsonKind(doc_, v) != PrJsonKind_Array) return out;
        for (PrJsonValueIndex e = prJsonFirst(doc_, v); e != kPrJsonMissing; e = prJsonAfter(doc_, v, e)) {
            if (prJsonKind(doc_, e) != PrJsonKind_String) return {};
            out.emplace_back(view(prJsonString(doc_, e)));
        }
        return out;
    }

    // An array of ids: whole numbers from 1 to kMaxInteger, strictly increasing (a queue is oldest first, and the server
    // numbers what it writes in order), at most kMaxQueued of them.
    std::vector<std::uint64_t> ids(std::string_view key) {
        std::vector<std::uint64_t> out;
        const PrJsonValueIndex v = member(key);
        const std::string bad = std::string("has \"") + std::string(key) + "\" that is not an array of ids (whole numbers "
            "from 1, strictly increasing, at most " + std::to_string(kMaxQueued) + ")";
        if (v == kPrJsonMissing) {
            fail(std::string("has no \"") + std::string(key) + "\"");
            return out;
        }
        if (prJsonKind(doc_, v) != PrJsonKind_Array) {
            fail(bad);
            return out;
        }
        for (PrJsonValueIndex e = prJsonFirst(doc_, v); e != kPrJsonMissing; e = prJsonAfter(doc_, v, e)) {
            const double d = prJsonNumber(doc_, e, -1);
            if (prJsonKind(doc_, e) != PrJsonKind_Number || d != std::floor(d) || d < 1 || d > double(kMaxInteger) ||
                    (!out.empty() && std::uint64_t(d) <= out.back()) || out.size() == kMaxQueued) {
                fail(bad);
                return {};
            }
            out.push_back(std::uint64_t(d));
        }
        return out;
    }

    bool boolean(std::string_view key, bool required) {
        const PrJsonValueIndex v = member(key);
        if (v == kPrJsonMissing) {
            if (required) {
                fail(std::string("has no \"") + std::string(key) + "\"");
            }
            return false;
        }
        if (prJsonKind(doc_, v) != PrJsonKind_True && prJsonKind(doc_, v) != PrJsonKind_False) {
            fail(std::string("has \"") + std::string(key) + "\" that is not true or false");
            return false;
        }
        return prJsonKind(doc_, v) == PrJsonKind_True;
    }

    std::optional<double> amount(std::string_view key) {
        const PrJsonValueIndex v = member(key);
        if (v == kPrJsonMissing)
            return std::nullopt;
        const double d = prJsonNumber(doc_, v, -1);
        if (prJsonKind(doc_, v) != PrJsonKind_Number || !std::isfinite(d) || d < 0) {
            fail(std::string("has \"") + std::string(key) + "\" that is not a finite number, zero or more");
            return std::nullopt;
        }
        return d;
    }

    // A member that is an object, or kPrJsonMissing when it is absent.
    PrJsonValueIndex object(std::string_view key) {
        const PrJsonValueIndex v = member(key);
        if (v != kPrJsonMissing && prJsonKind(doc_, v) != PrJsonKind_Object) {
            fail(std::string("has \"") + std::string(key) + "\" that is not an object");
            return kPrJsonMissing;
        }
        return v;
    }

    // The fields of a member object; take() keeps the first problem they met.
    Fields in(PrJsonValueIndex object) const { return Fields(doc_, object, kind_); }
    void take(const Fields& inner) {
        if (error_.empty())
            error_ = inner.error_;
    }

    void fail(const std::string& what) {
        if (error_.empty())
            error_ = "a \"" + kind_ + "\" message " + what;
    }
    const std::string& error() const { return error_; }

private:
    // The member named `key`; an absent or null member is missing (an optional field may be written as null).
    PrJsonValueIndex member(std::string_view key) const {
        const PrJsonValueIndex v = prJsonMember(doc_, object_, pr(key));
        return v == kPrJsonMissing || prJsonKind(doc_, v) == PrJsonKind_Null ? kPrJsonMissing : v;
    }

    const PrJson* doc_;
    PrJsonValueIndex object_;
    std::string kind_;
    std::string error_;
};

// A parsed line: the document and its kind, or why it is not a message.
struct Parsed {
    PrJson* doc = prJsonCreate();
    std::string kind;
    std::string error;

    explicit Parsed(std::string_view line) {
        const std::size_t bad = illFormedAt(line);
        if (bad != std::string_view::npos) {
            error = "the line is not UTF-8 (an ill-formed byte sequence at byte " + std::to_string(bad) + "); the "
                "writer must send UTF-8";
            return;
        }
        if (line.starts_with("\xEF\xBB\xBF")) {
            error = "the line starts with a byte-order mark; the writer must send each line without one";
            return;
        }
        std::size_t at = 0;
        if (!prJsonParse(doc, pr(line), &at)) {
            if (nestedTooDeeply(line))
                error = "the line's JSON is nested too deeply (more than " + std::to_string(kPrJsonMaxDepth) +
                    " arrays and objects inside each other); the writer must nest less";
            else
                error = "the line is not JSON (it stops making sense at byte " + std::to_string(at) + "); the writer "
                    "must send one JSON object per line";
            return;
        }
        const std::size_t lone = loneSurrogateAt(line);
        if (lone != std::string_view::npos) {
            error = "the line is not UTF-8: an escaped lone surrogate at byte " + std::to_string(lone) + " (a \\u "
                "escape of U+D800 to U+DFFF that is not half of a pair); the writer must send whole characters";
            return;
        }
        if (prJsonKind(doc, 0) != PrJsonKind_Object) {
            error = "the line is JSON but not an object; each line is one object with a \"kind\"";
            return;
        }
        const PrJsonValueIndex k = prJsonMember(doc, 0, pr("kind"));
        if (prJsonKind(doc, k) != PrJsonKind_String || prJsonString(doc, k).size == 0) {
            error = "the object has no \"kind\" string; each line names its kind, as {\"kind\":\"send\",...}";
            return;
        }
        kind = std::string(view(prJsonString(doc, k)));
    }
    ~Parsed() { prJsonDestroy(doc); }
    Parsed(const Parsed&) = delete;
    Parsed& operator=(const Parsed&) = delete;

    Fields fields() const { return Fields(doc, 0, kind); }
};

template <class Message>
Decoded<Message> result(Message message, const Fields& f) {
    Decoded<Message> d;
    if (!f.error().empty())
        d.error = f.error() + "; see docs/driver-protocol.md for its fields";
    else
        d.message = std::move(message);
    return d;
}

template <class Message>
Decoded<Message> refused(std::string why) {
    Decoded<Message> d;
    d.error = std::move(why);
    return d;
}

} // namespace

std::string_view billingName(Billing billing) {
    switch (billing) {
        case Billing::Subscription: return "subscription";
        case Billing::ApiKey: return "api-key";
        case Billing::None: break;
    }
    return "none";
}

std::string_view outcomeName(Outcome outcome) {
    switch (outcome) {
        case Outcome::Ok: return "ok";
        case Outcome::Stopped: return "stopped";
        case Outcome::Error: break;
    }
    return "error";
}

std::string_view errorCodeName(ErrorCode code) {
    switch (code) {
        case ErrorCode::Protocol: return "protocol";
        case ErrorCode::NoCredential: return "no-credential";
        case ErrorCode::SessionNotFound: return "session-not-found";
        case ErrorCode::Harness: return "harness";
        case ErrorCode::UsageLimit: return "usage-limit";
        case ErrorCode::ModelLimit: return "model-limit";
        case ErrorCode::RateLimit: return "rate-limit";
        case ErrorCode::Unreachable: return "unreachable";
        case ErrorCode::Other: break;
    }
    return "other";
}

namespace {

// The line `w` wrote for `message`, if the decoder reads it back equal; otherwise why not.
template <class Message, class Decode>
Encoded checked(Writer& w, const Message& message, Decode decode) {
    Encoded e = w.finish();
    if (!e.error.empty())
        return e;
    const auto d = decode(std::string_view(e.line).substr(0, e.line.size() - 1));
    if (d.message && *d.message == message)
        return e;
    e.line.clear();
    e.error = "cannot encode the message: " + (d.message ? "it would not read back as written (a string that is not "
        "UTF-8, or a value outside its type)" : d.error);
    return e;
}

} // namespace

Encoded encode(const ServerMessage& message) {
    Writer w;
    std::visit(ServerEncoder{w}, message);
    return checked(w, message, decodeServerMessage);
}

Encoded encode(const DriverMessage& message) {
    Writer w;
    std::visit(DriverEncoder{w}, message);
    return checked(w, message, decodeDriverMessage);
}

Decoded<ServerMessage> decodeServerMessage(std::string_view line) {
    const Parsed p(line);
    if (!p.error.empty())
        return refused<ServerMessage>(p.error);
    Fields f = p.fields();
    if (p.kind == "send") {
        Send m;
        m.turn = f.turn();
        m.prompt = f.str("prompt", true);
        m.wake = f.boolean("wake", false);
        m.goalCommand = f.boolean("goalCommand", false);
        if (m.wake && m.goalCommand) f.fail("a wake cannot be a native goal command");
        return result<ServerMessage>(std::move(m), f);
    }
    if (p.kind == "stop")
        return result<ServerMessage>(Stop{f.turn()}, f);
    if (p.kind == "settings") {
        Settings m;
        m.model = f.str("model", false, true);
        m.effort = f.str("effort", false, true);
        if (f.error().empty() && m.model.empty() && m.effort.empty())
            f.fail("has neither \"model\" nor \"effort\"");
        return result<ServerMessage>(std::move(m), f);
    }
    if (p.kind == "server") {
        return result<ServerMessage>(ServerInfo{f.strings("features", true), f.str("roadmap", false), f.str("cairn", false), f.str("cairnStore", false),
            f.str("reserve", false), f.str("reserveContext", false), f.str("toolPrincipal", false), f.str("toolkit", false), f.str("sandbox", false), f.str("vault", false), f.str("vaultContext", false), f.str("fleetConfig", false), f.str("fleetStore", false), f.str("fleetScope", false),
            f.str("sprint", false), f.str("sprintServices", false), f.str("nova", false), f.str("source", false), f.str("build", false), f.str("version", false), f.str("cairnSession", false),
            f.str("cairnPrevious", false)}, f);
    }
    if (p.kind == "bus-result") {
        BusResult m{f.str("nonce", true, true), f.str("receipt", true), f.str("error", true)};
        return result<ServerMessage>(std::move(m), f);
    }
    if (p.kind == "secret") {
        SecretAnswer m;
        m.ask = f.integer("ask", true, 1, kMaxInteger).value_or(0);
        const std::string outcome = f.str("outcome", true);
        if (outcome == "stored") {
            m.stored = true;
            m.reason = f.str("reason", false, true);
        } else if (outcome == "refused") {
            m.reason = f.str("reason", true, true);
        } else if (f.error().empty()) {
            f.fail("has \"outcome\" \"" + outcome + "\"; it is one of stored, refused");
        }
        return result<ServerMessage>(std::move(m), f);
    }
    if (p.kind == "steer" || p.kind == "follow-up") {
        const std::uint64_t turn = f.turn();
        const std::uint64_t id = f.integer("id", true, 1, kMaxInteger).value_or(0);
        std::string text = f.str("text", true);
        if (p.kind == "steer") {
            return result<ServerMessage>(Steer{turn, id, std::move(text), f.boolean("goalCommand", false),
                                               f.boolean("person", false)}, f);
        }
        return result<ServerMessage>(FollowUp{turn, id, std::move(text)}, f);
    }
    return result<ServerMessage>(Unknown{p.kind}, f);
}

Decoded<DriverMessage> decodeDriverMessage(std::string_view line) {
    const Parsed p(line);
    if (!p.error.empty())
        return refused<DriverMessage>(p.error);
    Fields f = p.fields();
    const std::string& kind = p.kind;
    if (kind == "hello") {
        Hello m;
        m.protocol = int(f.integer("protocol", true, 1, 1u << 30).value_or(0));
        m.harness = f.str("harness", true, true);
        m.features = f.strings("features", false);
        return result<DriverMessage>(std::move(m), f);
    }
    if (kind == "credential") {
        Credential m;
        const std::string billing = f.str("billing", true);
        if (billing == "subscription")
            m.billing = Billing::Subscription;
        else if (billing == "api-key")
            m.billing = Billing::ApiKey;
        else if (billing != "none")
            f.fail("has \"billing\" \"" + billing + "\"; it is one of subscription, api-key, none");
        m.plan = f.str("plan", false);
        return result<DriverMessage>(std::move(m), f);
    }
    if (kind == "session") {
        Session m{f.str("id", true)};
        if (f.error().empty() && !isSessionId(m.id))
            f.fail("has an \"id\" that is not 1 to 256 printable ASCII characters without spaces, not starting with "
                "-; it becomes an argument of the driver's command line");
        return result<DriverMessage>(std::move(m), f);
    }
    if (kind == "text") {
        Text m;
        m.turn = f.turn();
        m.delta = f.str("delta", true);
        m.beforePrompt = f.boolean("beforePrompt", false);
        return result<DriverMessage>(std::move(m), f);
    }
    if (kind == "text-end")
        return result<DriverMessage>(TextEnd{f.turn()}, f);
    if (kind == "quota")
        return result<DriverMessage>(Quota{unsigned(f.integer("minutes", true, 1, 525600).value_or(0)),
            unsigned(f.integer("used_percent", true, 0, INT32_MAX).value_or(0)), f.str("model", false, true)}, f);
    if (kind == "child-agents") {
        ChildAgents m{static_cast<std::uint32_t>(f.integer("count", true, 0, UINT32_MAX - 1).value_or(0))};
        // Labels are for display only, so a bad one never refuses the line (and never ends the driver): labels that are
        // not an array of strings are dropped, those past the count or kMaxChildLabels are let go, and a label with a
        // control character, a line break or more than kMaxChildLabel bytes reads as none ("unlabelled").
        m.labels = f.lenientStrings("labels");
        m.labels.resize(std::min<std::size_t>(m.labels.size(), std::min<std::size_t>(m.count, kMaxChildLabels)));
        for (auto& label : m.labels)
            if (breaksTheLine(label) || label.size() > kMaxChildLabel) label.clear();
        // Each child's model and effort (/agents), lenient the same way: a bad one reads as none ("—").
        for (auto* field : {&m.models, &m.efforts}) {
            *field = f.lenientStrings(field == &m.models ? "models" : "efforts");
            field->resize(std::min<std::size_t>(field->size(), std::min<std::size_t>(m.count, kMaxChildLabels)));
            for (auto& value : *field)
                if (breaksTheLine(value) || value.size() > kMaxChildModel) value.clear();
        }
        return result<DriverMessage>(std::move(m), f);
    }
    if (kind == "tool") {
        Tool m;
        m.turn = f.turn();
        m.name = f.str("name", true, true);
        m.summary = f.str("summary", true);
        if (breaksTheLine(m.name))
            f.fail("has a \"name\" with a control character or a line break; a name is one line");
        if (breaksTheLine(m.summary))
            f.fail("has a \"summary\" with a control character or a line break; a summary is one line");
        return result<DriverMessage>(std::move(m), f);
    }
    if (kind == "session-usage") {
        SessionUsage m;
        m.contextUsed = f.integer("context_used", false, 0, kMaxInteger);
        m.contextWindow = f.integer("context_window", false, 1, kMaxInteger);
        m.inputTokens = f.integer("input_tokens", false, 0, kMaxInteger);
        m.outputTokens = f.integer("output_tokens", false, 0, kMaxInteger);
        m.cacheReadTokens = f.integer("cache_read_tokens", false, 0, kMaxInteger);
        m.cacheWriteTokens = f.integer("cache_write_tokens", false, 0, kMaxInteger);
        m.sessionCostUsd = f.amount("session_cost_usd");
        return result<DriverMessage>(std::move(m), f);
    }
    if (kind == "done") {
        Done m;
        m.turn = f.turn();
        const std::string outcome = f.str("outcome", true);
        if (outcome == "stopped")
            m.outcome = Outcome::Stopped;
        else if (outcome == "error")
            m.outcome = Outcome::Error;
        else if (outcome != "ok")
            f.fail("has \"outcome\" \"" + outcome + "\"; it is one of ok, stopped, error");
        m.sessionCostUsd = f.amount("session_cost_usd");
        const PrJsonValueIndex usage = f.object("usage");
        if (usage != kPrJsonMissing) {
            Fields u = f.in(usage);
            auto count = [&u](std::string_view key) { return u.integer(key, false, 0, kMaxInteger); };
            m.usage = Usage{count("input_tokens"), count("output_tokens"), count("cache_read_tokens"),
                count("cache_write_tokens")};
            f.take(u);
        }
        return result<DriverMessage>(std::move(m), f);
    }
    if (kind == "error") {
        Error m;
        m.cause = f.str("cause", true, true);
        m.fix = f.str("fix", true, true);
        const std::uint64_t turn = f.turn(false);
        if (turn != 0)
            m.turn = turn;
        const std::string code = f.str("code", false);
        for (ErrorCode c : {ErrorCode::Protocol, ErrorCode::NoCredential, ErrorCode::SessionNotFound,
                 ErrorCode::Harness, ErrorCode::UsageLimit, ErrorCode::ModelLimit, ErrorCode::RateLimit,
                 ErrorCode::Unreachable})
            if (code == errorCodeName(c))
                m.code = c;
        m.resetsAt = f.integer("resets_at", false, 1, kMaxInteger);
        m.check = f.str("check", false);
        m.path = f.str("path", false);
        m.errnoName = f.str("errno", false);
        m.signal = f.integer("signal", false, 0, 255);
        m.status = f.integer("status", false, 0, 255);
        return result<DriverMessage>(std::move(m), f);
    }
    if (kind == "bus-query") {
        BusQuery m{f.turn(), f.str("nonce", true, true), f.str("action", true, true)};
        m.to = f.str("to", false);
        m.text = f.str("text", false);
        m.id = f.str("id", false);
        m.name = f.str("name", false);
        m.attach = f.strings("attach", false);
        return result<DriverMessage>(std::move(m), f);
    }
    if (kind == "house") {
        House m{f.turn(), f.str("nonce", true, true), f.str("action", true, true), f.str("did", false), f.str("happened", false),
                f.str("expected", false), f.str("often", false), f.str("round", false), f.str("good", false),
                f.str("comfortable", false), f.str("love", false), f.str("verb", false), f.str("key", false),
                f.str("value", false), f.str("who", false),
                f.str("guild_id", false), f.str("channel_id", false), f.str("message_id", false),
                f.str("text", false), f.str("emoji", false), f.integer("limit", false, 0, kMaxInteger)};
        return result<DriverMessage>(std::move(m), f);
    }
    if (kind == "ledger") {
        LedgerQuery m{f.turn(), f.str("nonce", true, true), f.str("action", true, true), f.str("id", false),
                      f.str("what", false), f.str("until", false), f.str("how_to_stop", false), f.str("state", false),
                      f.str("note", false)};
        return result<DriverMessage>(std::move(m), f);
    }
    if (kind == "mail") {
        MailCall m{f.turn(), f.str("nonce", true, true), f.str("action", true, true), f.str("folder", false),
                   f.str("uid", false), f.strings("to", false), f.str("subject", false), f.str("body", false),
                   f.integer("limit", false, 1, 50)};
        return result<DriverMessage>(std::move(m), f);
    }
    if (kind == "bsky") {
        BskyCall m{f.turn(), f.str("nonce", true, true), f.str("action", true, true), f.str("text", false),
                   f.str("uri", false), f.str("cid", false), f.str("actor", false),
                   f.integer("limit", false, 1, 50)};
        return result<DriverMessage>(std::move(m), f);
    }
    if (kind == "bus-send") {
        BusSend m{f.turn(), f.str("nonce", true, true), f.str("to", true, true), f.str("subject", true, true),
                  f.str("body", true), f.str("reply_to", false)};
        m.at = f.str("at", false);
        m.in = f.str("in", false);
        m.key = f.str("key", false);
        m.every = f.str("every", false);
        return result<DriverMessage>(std::move(m), f);
    }
    if (kind == "ask-secret") {
        AskSecret m;
        m.ask = f.integer("ask", true, 1, kMaxInteger).value_or(0);
        m.vault = f.boolean("vault", false);
        m.account = f.str("account", !m.vault, !m.vault);
        m.what = f.str("what", true, true);
        m.why = f.str("why", !m.vault);
        if (breaksTheLine(m.why)) {
            f.fail("has a \"why\" with a control character or a line break; a reason is one line");
        }
        return result<DriverMessage>(std::move(m), f);
    }
    if (kind == "queue") {
        Queue m;
        m.turn = f.turn();
        m.steer = f.ids("steer");
        m.followUp = f.ids("follow_up");
        return result<DriverMessage>(std::move(m), f);
    }
    if (kind == "settled") {
        Settled m;
        m.turn = f.turn();
        m.aborted = f.boolean("aborted", true);
        return result<DriverMessage>(m, f);
    }
    if (kind == "wake")
        return result<DriverMessage>(Wake{f.str("prompt", true, true)}, f);
    if (kind == "busy")
        return result<DriverMessage>(Busy{f.boolean("busy", true)}, f);
    if (kind == "goal") {
        GoalReport m{f.str("state", true), f.str("text", false), f.str("cause", false)};
        if (f.error().empty() && m.state != "set" && m.state != "cleared" && m.state != "refused")
            f.fail("has \"state\" \"" + m.state + "\"; it is one of set, cleared, refused");
        else if (f.error().empty() && m.state == "set" && m.text.empty())
            f.fail("is a goal \"set\" with no \"text\"");
        return result<DriverMessage>(std::move(m), f);
    }
    if (kind == "name")
        return result<DriverMessage>(SessionName{f.str("text", true)}, f);
    if (kind == "session-open")
        return result<DriverMessage>(SessionOpen{f.turn(), f.str("nonce", true, true), f.str("name", true, true),
                                                 f.str("brief", true, true)}, f);
    if (kind == "compaction") {
        // A phase this version does not know is a later driver's: skipped as an unknown kind is (rule 8), not refused.
        const std::string phase = f.str("phase", true, true);
        if (phase == "start")
            return result<DriverMessage>(Compaction{true, true}, f);
        if (phase == "end")
            return result<DriverMessage>(Compaction{false, f.boolean("ok", true)}, f);
        if (!phase.empty())
            return result<DriverMessage>(Unknown{kind}, f);
        return result<DriverMessage>(Compaction{}, f);
    }
    return result<DriverMessage>(Unknown{kind}, f);
}

void LineReader::feed(std::string_view bytes, std::vector<Line>& out) {
    while (!bytes.empty()) {
        const std::size_t newline = bytes.find('\n');
        const std::string_view piece = bytes.substr(0, newline);
        if (!dropping_) {
            if (partial_.size() + piece.size() > kMaxLineBytes) {
                out.push_back(Line{{}, "line " + std::to_string(lineNumber_) + " is longer than the protocol's limit "
                    "of " + std::to_string(kMaxLineBytes) + " bytes and was dropped; the writer must keep each line "
                    "within it (stream long text as several deltas)", lineNumber_});
                partial_.clear();
                dropping_ = true;
            } else {
                partial_.append(piece);
            }
        }
        if (newline == std::string_view::npos)
            return;
        if (!dropping_) {
            if (partial_.ends_with('\r'))
                partial_.pop_back();
            out.push_back(Line{std::move(partial_), {}, lineNumber_});
        }
        partial_.clear();
        dropping_ = false;
        ++lineNumber_;
        bytes.remove_prefix(newline + 1);
    }
}

void LineReader::finish(std::vector<Line>& out) {
    if (!partial_.empty() && !dropping_)
        out.push_back(Line{{}, "the stream ended inside line " + std::to_string(lineNumber_) + " (" +
            std::to_string(partial_.size()) + " bytes with no newline); the writer must end every line with a "
            "newline", lineNumber_});
    partial_.clear();
    dropping_ = false;
}

bool LineReader::restore(const State& state) {
    if (state.lineNumber == 0 || state.partial.size() > kMaxLineBytes || (state.dropping && !state.partial.empty()) ||
        state.partial.find('\n') != std::string::npos)
        return false;
    partial_ = state.partial;
    dropping_ = state.dropping;
    lineNumber_ = state.lineNumber;
    return true;
}

template <class Message>
void MessageReader<Message>::decode(std::vector<Item>& out) {
    for (LineReader::Line& line : lines_) {
        if (!line.error.empty()) {
            out.push_back(Item{std::nullopt, std::move(line.error)});
            continue;
        }
        Item item;
        if constexpr (std::is_same_v<Message, ServerMessage>)
            item = decodeServerMessage(line.text);
        else
            item = decodeDriverMessage(line.text);
        if (!item.error.empty())
            item.error = "line " + std::to_string(line.number) + ": " + item.error;
        out.push_back(std::move(item));
    }
}

template class MessageReader<ServerMessage>;
template class MessageReader<DriverMessage>;

} // namespace nexus::driver
