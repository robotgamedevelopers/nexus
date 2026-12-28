// nexus application: nexus_bsky's calls (bsky.h).
#include "app/outbound/bsky.h"

#include <algorithm>
#include <cstdio>
#include <optional>
#include <vector>

#include "app/broker/json.h"
#include "app/outbound/connection.h"
#include "app/outbound/text.h"

namespace nexus::app::outbound {
namespace {

using broker::JsonValue;

constexpr const char* kPasswordMarker = "@@BSKY-APP-PASSWORD@@";  // no handle can hold it: '@' is in none
constexpr const char* kSessionToken = "BSKY_SESSION";

bool is_digit(char c) { return c >= '0' && c <= '9'; }
bool is_alnum(char c) { return is_digit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
bool is_space(char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }
bool starts_with(std::string_view s, std::string_view head) { return s.substr(0, head.size()) == head; }

// v1 containsBskySecretRef.
bool names_credential(std::string_view s) {
    for (std::size_t at = 0; (at = s.find("BSKY_", at)) != std::string_view::npos; at += 5) {
        const auto word = [](char c) { return is_alnum(c) || c == '_'; };
        if ((at == 0 || !word(s[at - 1])) && at + 5 < s.size() && word(s[at + 5])) return true;
    }
    return false;
}

bool has_control_or_space(std::string_view s) {
    return std::any_of(s.begin(), s.end(), [](char c) {
        const unsigned char b = static_cast<unsigned char>(c);
        return b <= 0x20u || b == 0x7Fu;
    });
}

bool all_of(std::string_view s, std::string_view also) {
    return std::all_of(s.begin(), s.end(),
                       [&](char c) { return is_alnum(c) || also.find(c) != std::string_view::npos; });
}

// v1 isValidActor: a handle or a DID, with or without its '@'.
bool valid_actor(std::string_view s) {
    if (starts_with(s, "@")) s.remove_prefix(1);
    if (s.size() < 3 || s.size() > 253 || has_control_or_space(s)) return false;
    if (starts_with(s, "did:")) {
        const std::size_t colon = s.find(':', 4);
        if (colon == std::string_view::npos || colon == 4 || colon + 1 >= s.size()) return false;
        const std::string_view method = s.substr(4, colon - 4);
        return std::all_of(method.begin(), method.end(), [](char c) { return is_digit(c) || (c >= 'a' && c <= 'z'); }) &&
               all_of(s.substr(colon + 1), "._-:%");
    }
    return s.find('.') != std::string_view::npos && all_of(s, ".-") && s.front() != '.' && s.back() != '.' &&
           s.find("..") == std::string_view::npos;
}

std::uint32_t code_point(std::string_view s, std::size_t i, std::size_t n) {
    const auto at = [&](std::size_t k) { return static_cast<std::uint32_t>(static_cast<unsigned char>(s[i + k])); };
    if (n == 1) return at(0);
    std::uint32_t cp = at(0) & (0xFFu >> (n + 1));
    for (std::size_t k = 1; k < n; ++k) cp = (cp << 6) | (at(k) & 0x3Fu);
    return cp;
}

// v1 isCombiningOrModifier.
bool joins_the_last(std::uint32_t cp) {
    const auto in = [cp](std::uint32_t a, std::uint32_t b) { return cp >= a && cp <= b; };
    return in(0x0300, 0x036F) || in(0x1AB0, 0x1AFF) || in(0x1DC0, 0x1DFF) || in(0x20D0, 0x20FF) || in(0xFE00, 0xFE0F) ||
           in(0xFE20, 0xFE2F) || in(0xE0100, 0xE01EF) || in(0x1F3FB, 0x1F3FF);
}

std::string replace_all(std::string s, std::string_view from, std::string_view to) {
    if (from.empty()) return s;
    for (std::size_t at = 0; (at = s.find(from, at)) != std::string::npos; at += to.size()) s.replace(at, from.size(), to);
    return s;
}

// v1's sanitize without its secrets: a control character is a space (a newline too, unless `lines`), C1 controls and
// the Unicode line separators go. A byte that is no UTF-8 is U+FFFD.
std::string clean(std::string_view s, bool lines) {
    std::string out;
    for (std::size_t i = 0; i < s.size();) {
        const std::size_t n = utf8_step(s, i);
        if (n == 0) {
            out += "\xEF\xBF\xBD";
            ++i;
            continue;
        }
        const std::uint32_t cp = code_point(s, i, n);
        if (cp < 0x20u) out.push_back(cp == '\t' || (lines && cp == '\n') ? s[i] : ' ');
        else if (cp != 0x7Fu && !(cp >= 0x80u && cp <= 0x9Fu) && cp != 0x2028u && cp != 0x2029u) out.append(s.data() + i, n);
        i += n;
    }
    return out;
}

// At most `most` bytes, whole characters.
std::string cut(std::string s, std::size_t most) {
    if (s.size() > most) {
        while (most > 0 && (static_cast<unsigned char>(s[most]) & 0xC0u) == 0x80u) --most;
        s.resize(most);
    }
    return s;
}

std::string field(const JsonValue& v, const char* key) {
    std::string out;
    v.get_string(key, out);
    return out;
}

// v.key when it is an object, else an empty one.
const JsonValue& object(const JsonValue& v, const char* key) {
    static const JsonValue kNone = JsonValue::make_object();
    const JsonValue* found = v.find(key);
    return found != nullptr && found->is_object() ? *found : kNone;
}

const JsonValue::Array& array(const JsonValue& v, const char* key) {
    static const JsonValue::Array kNone;
    const JsonValue* found = v.find(key);
    return found != nullptr && found->is_array() ? found->array_val : kNone;
}

std::string either(std::string first, std::string second) { return first.empty() ? second : first; }

// Takes the token `"key":"..."` out of an answer's text before the text is parsed, so that no other copy of it is made;
// what it leaves there is a run of '-'. Empty when it is not there as a plain token.
vault::SecretBytes take_token(std::string& body, std::string_view key) {
    const std::string quoted = "\"" + std::string(key) + "\"";
    std::size_t at = body.find(quoted);
    if (at == std::string::npos) return {};
    at += quoted.size();
    const auto skip = [&] { while (at < body.size() && is_space(body[at])) ++at; };
    skip();
    if (at >= body.size() || body[at] != ':') return {};
    ++at;
    skip();
    if (at >= body.size() || body[at] != '"') return {};
    std::size_t end = ++at;
    while (end < body.size() && (is_alnum(body[end]) || std::string_view("._-~+/=").find(body[end]) != std::string_view::npos)) ++end;
    if (end == at || end >= body.size() || body[end] != '"') return {};
    vault::SecretBytes token(std::string_view(body).substr(at, end - at));
    std::fill(body.begin() + static_cast<std::ptrdiff_t>(at), body.begin() + static_cast<std::ptrdiff_t>(end), '-');
    return token;
}

// The vault's password, with a copy kept until the call ends, to take it out of whatever the server says (v1 did).
class KeptPassword final : public SecretSource {
public:
    explicit KeptPassword(SecretSource* vault) : vault_(vault) {}
    vault::SecretBytes kept;
    bool lease(std::string_view seat, std::string_view name, vault::SecretBytes& out, std::string& why) override {
        if (!vault_->lease(seat, name, out, why)) return false;
        kept = out;
        return true;
    }

private:
    SecretSource* vault_;
};

// The session's token, for the requests after createSession: HttpsClient leases, scrubs and wipes it as any credential.
class SessionToken final : public SecretSource {
public:
    vault::SecretBytes token;
    bool lease(std::string_view, std::string_view, vault::SecretBytes& out, std::string& why) override {
        if (token.empty()) {
            why = "no session";
            return false;
        }
        out = token;
        return true;
    }
};

// One nexus_bsky call: its requests share one deadline. A request that fails leaves its answer in `stop`.
class Session {
public:
    Session(TlsBackend& backend, SecretSource* secrets, const ClockMsFn& clock, const BskyAccount& account,
            const std::atomic<bool>& cancel, AnswerRoom* room, engine::JobPause* pause)
        : password_(secrets), first_(backend, &password_, clock), rest_(backend, &session_, clock), clock_(clock), account_(account),
          cancel_(cancel), room_(room, account.seat, clock_, cancel, pause), end_(now() + kBskyTimeoutMs) {
        while (!account_.pds.empty() && account_.pds.back() == '/') account_.pds.pop_back();
    }

    std::optional<BskyAnswer> stop;
    std::string did, handle;

    bool open() {
        constexpr const char* kName = "com.atproto.server.createSession";
        JsonValue body = JsonValue::make_object();
        body.set("identifier", JsonValue::make_string(account_.handle));
        body.set("password", JsonValue::make_string(kPasswordMarker));
        HttpsCall c = request("POST", kName, {}, &body);
        Credential password;
        password.seat = account_.seat;
        password.name = account_.secret_name;
        password.into = Credential::Into::json_body;
        password.body_marker = kPasswordMarker;
        c.credential = password;
        HttpsAnswer a = send(first_, c, kBskyRequestTimeoutMs);
        session_.token = take_token(a.body, "accessJwt");
        refresh_ = take_token(a.body, "refreshJwt");
        JsonValue out;
        if (!judge(kName, a, out)) return false;
        did = field(out, "did");
        handle = either(field(out, "handle"), account_.handle);
        return (!session_.token.empty() && !did.empty()) || fail("createSession did not return accessJwt and did.");
    }

    // The answer's JSON object (an empty one for no body); false with `stop` set.
    bool call(const char* method, const std::string& name, const std::string& query, const JsonValue* body,
              JsonValue& out, std::uint64_t timeout_ms = kBskyRequestTimeoutMs) {
        forget(out);
        HttpsCall c = request(method, name, query, body);
        Credential token;
        token.seat = account_.seat;
        token.name = kSessionToken;
        token.prefix = "Bearer ";
        c.credential = token;
        return judge(name, send(rest_, c, timeout_ms), out);
    }

    // The last answer is done with: it goes, and its room with it.
    void forget(JsonValue& out) {
        out = JsonValue::make_null();
        hold_.give_back();
    }

    // True when the call must end whatever the last request was for: it was stopped, or its time is up.
    bool over() const { return cancel_.load(std::memory_order_acquire) || now() >= end_; }

    bool fail(const std::string& why, Outcome outcome = Outcome::failed) {
        std::string line = redacted(clean(why, false));
        const std::size_t first = line.find_first_not_of(' ');
        line = first == std::string::npos ? std::string() : line.substr(first, line.find_last_not_of(' ') - first + 1);
        stop = BskyAnswer{outcome, {}, cut(std::move(line), 400)};
        return false;
    }

    // v1's last pass over an answer: no token in it, bounded, no newline at its end.
    BskyAnswer answer(const std::string& text) const {
        std::string out = cut(redacted(clean(text, true)), kBskyMaxAnswerBytes);
        while (!out.empty() && out.back() == '\n') out.pop_back();
        return BskyAnswer{Outcome::ok, out.empty() ? "ok" : std::move(out), {}};
    }

private:
    std::uint64_t now() const { return clock_ ? clock_() : 0; }

    HttpsCall request(const char* method, const std::string& name, const std::string& query, const JsonValue* body) const {
        HttpsCall c;
        c.method = method;
        c.url = account_.pds + "/xrpc/" + name + (query.empty() ? std::string() : "?" + query);
        c.headers = {{"Accept", "application/json"}, {"User-Agent", "nexus-bsky/1.0"}};
        if (body != nullptr) {
            c.headers.emplace_back("Content-Type", "application/json");
            c.body = broker::dump_json(*body);
        }
        c.max_response_bytes = kDefaultMaxResponseBytes;  // v1's MAX_BYTES
        return c;
    }

    HttpsAnswer send(HttpsClient& client, HttpsCall& c, std::uint64_t timeout_ms) {
        timeout_ms_ = timeout_ms;
        const std::uint64_t at = now();
        if (at >= end_) {
            HttpsAnswer late;
            late.outcome = Outcome::timed_out;
            return late;
        }
        c.timeout_ms = std::min(timeout_ms, end_ - at);
        return client.call(c, cancel_);
    }

    bool judge(const std::string& name, const HttpsAnswer& a, JsonValue& out) {
        out = JsonValue::make_object();
        switch (a.outcome) {
            case Outcome::ok: break;
            case Outcome::cancelled: return fail("cancelled", Outcome::cancelled);
            case Outcome::timed_out:
                if (now() >= end_) return too_late();
                return fail(name + " timed out after " + std::to_string(timeout_ms_ / 1000) + "s", Outcome::timed_out);
            case Outcome::refused: return fail(a.error, Outcome::refused);
            case Outcome::failed: return fail(name + " request failed: " + a.error);
            case Outcome::too_large: return fail(name + " failed: " + a.error);
        }
        // The request is done, and may have posted something: waiting to read its answer ends only with the call's cancel.
        const std::uint64_t before = room_.waited_ms();
        const bool taken = room_.take(hold_, a.body.size(), kJsonCostPerByte);
        end_ += room_.waited_ms() - before;
        if (!taken) return fail("cancelled", Outcome::cancelled);
        const std::string body = replace_invalid_utf8(a.body);
        std::string why;
        if (a.status >= 200 && a.status < 300) {
            if (body.empty()) return true;
            if (!broker::parse_json(body, out, why, false, 4 * kDefaultMaxResponseBytes, kServiceJsonDepth)) {
                return fail(name + " failed: the answer is not JSON (" + why + ")");
            }
            return out.is_object() || fail(name + " failed: the answer is not a JSON object");
        }
        std::string detail = "HTTP " + std::to_string(a.status);
        JsonValue said;
        if (broker::parse_json(body, said, why, false, 4 * kDefaultMaxResponseBytes, kServiceJsonDepth) && said.is_object()) {
            const std::string error = field(said, "error"), message = field(said, "message");
            if (!error.empty() || !message.empty()) detail += " " + error + ": " + message;
            while (detail.back() == ':' || detail.back() == ' ') detail.pop_back();
        } else if (!body.empty()) {
            detail += ": " + cut(body, 200);
        }
        return fail(name + " failed (" + detail + ")");
    }

    bool too_late() {
        return fail("Bluesky call timed out after " + std::to_string(kBskyTimeoutMs / 1000) + " s.", Outcome::timed_out);
    }

    // v1's sanitize's secrets: the password, both tokens, and whatever follows "Bearer". Of cleaned text, as it is shown: a
    // character that cleaning drops cannot hide one.
    std::string redacted(std::string s) const {
        s = replace_all(std::move(s), password_.kept.view_utf8(), "<REDACTED>");
        s = replace_all(std::move(s), session_.token.view_utf8(), "<REDACTED>");
        s = replace_all(std::move(s), refresh_.view_utf8(), "<REDACTED>");
        for (std::size_t at = 0; (at = s.find("Bearer", at)) != std::string::npos;) {
            std::size_t from = at + 6;
            while (from < s.size() && is_space(s[from])) ++from;
            std::size_t to = from;
            while (to < s.size() && (is_alnum(s[to]) || s[to] == '.' || s[to] == '_' || s[to] == '-')) ++to;
            at += 6;
            if (from == at || to == from) continue;
            s.replace(at, to - at, " <REDACTED>");
            at += 11;
        }
        return s;
    }

    KeptPassword password_;  // these two before the clients that hold their addresses
    SessionToken session_;
    vault::SecretBytes refresh_;
    HttpsClient first_;  // createSession: the vault's password
    HttpsClient rest_;   // everything after: the session's token
    const ClockMsFn& clock_;
    BskyAccount account_;
    const std::atomic<bool>& cancel_;
    RoomWait room_;
    AnswerRoom::Hold hold_;  // for the last answer, parsed
    std::uint64_t end_;
    std::uint64_t timeout_ms_ = 0;
};

// v1's now_utc: 2026-12-24T19:00:00.123Z.
std::string iso_time(std::int64_t unix_ms) {
    constexpr std::int64_t kDay = 86400000;
    const std::int64_t days = unix_ms / kDay - (unix_ms % kDay < 0 ? 1 : 0);
    const int ms = static_cast<int>(unix_ms - days * kDay);
    const CivilDate date = civil_date(days);
    char buf[96];
    std::snprintf(buf, sizeof buf, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", static_cast<int>(date.year),
                  static_cast<int>(date.month), static_cast<int>(date.day), ms / 3600000, ms / 60000 % 60,
                  ms / 1000 % 60, ms % 1000);
    return buf;
}

JsonValue strings(std::initializer_list<std::pair<const char*, std::string>> members) {
    JsonValue v = JsonValue::make_object();
    for (const auto& [key, value] : members) v.set(key, JsonValue::make_string(value));
    return v;
}

JsonValue facet(std::size_t from, std::size_t to, JsonValue feature) {
    JsonValue index = JsonValue::make_object();
    index.set("byteStart", JsonValue::make_int(static_cast<std::int64_t>(from)));
    index.set("byteEnd", JsonValue::make_int(static_cast<std::int64_t>(to)));
    JsonValue features = JsonValue::make_array();
    features.array_val.push_back(std::move(feature));
    JsonValue v = JsonValue::make_object();
    v.set("index", std::move(index));
    v.set("features", std::move(features));
    return v;
}

// v1's extract_facets: the text's links, and its mentions whose handle the server knows. A lookup that fails leaves a
// mention plain. False (with s.stop) only when the call is over.
bool add_facets(Session& s, const std::string& text, JsonValue& record) {
    struct Found {
        std::size_t from, to;
        JsonValue facet;
    };
    std::vector<Found> found;
    for (std::size_t at = 0; (at = text.find("http", at)) != std::string::npos;) {
        const std::string_view rest = std::string_view(text).substr(at);
        const std::size_t scheme = starts_with(rest, "https://") ? 8 : starts_with(rest, "http://") ? 7 : 0;
        std::size_t end = at + scheme;
        while (end < text.size() && !is_space(text[end]) && std::string_view("<>()").find(text[end]) == std::string_view::npos) ++end;
        if (scheme == 0 || end == at + scheme) {
            at += 4;
            continue;
        }
        std::size_t last = end;
        while (std::string_view(".,!?:;)").find(text[last - 1]) != std::string_view::npos) --last;
        found.push_back({at, last, facet(at, last, strings({{"$type", "app.bsky.richtext.facet#link"},
                                                           {"uri", text.substr(at, last - at)}}))});
        at = end;
    }
    const std::size_t links = found.size();
    const auto label = [&](std::size_t i) {
        while (i < text.size() && (is_alnum(text[i]) || text[i] == '-')) ++i;
        return i;
    };
    for (std::size_t at = 0; (at = text.find('@', at)) != std::string::npos;) {
        const std::size_t from = at++;
        if (from > 0 && !is_space(text[from - 1]) && text[from - 1] != '(') continue;
        std::size_t end = label(from + 1);
        if (end == from + 1) continue;
        bool dotted = false;
        while (end < text.size() && text[end] == '.' && label(end + 1) > end + 1) {
            end = label(end + 1);
            dotted = true;
        }
        if (!dotted) continue;
        at = end;
        if (std::any_of(found.begin(), found.begin() + static_cast<std::ptrdiff_t>(links),
                        [&](const Found& f) { return !(end <= f.from || from >= f.to); })) {
            continue;
        }
        JsonValue known;
        const std::string handle = text.substr(from + 1, end - from - 1);
        const bool answered = s.call("GET", "com.atproto.identity.resolveHandle", "handle=" + percent_encode(handle),
                                     nullptr, known, kBskyMentionTimeoutMs);
        if (!answered) {
            if (s.over()) return false;
            s.stop.reset();
            continue;
        }
        if (const std::string did = field(known, "did"); starts_with(did, "did:")) {
            found.push_back({from, end, facet(from, end, strings({{"$type", "app.bsky.richtext.facet#mention"}, {"did", did}}))});
        }
    }
    if (found.empty()) return true;
    std::sort(found.begin(), found.end(), [](const Found& a, const Found& b) { return a.from < b.from; });
    JsonValue facets = JsonValue::make_array();
    for (Found& f : found) facets.array_val.push_back(std::move(f.facet));
    record.set("facets", std::move(facets));
    return true;
}

bool create(Session& s, const char* collection, JsonValue record, JsonValue& created) {
    JsonValue body = strings({{"repo", s.did}, {"collection", collection}});
    body.set("record", std::move(record));
    return s.call("POST", "com.atproto.repo.createRecord", {}, &body, created);
}

// Differences from v1 besides: a text that is not UTF-8 is refused by name; an answer over 256 KiB is refused as too large
// (v1 cut it, and its JSON then failed); an entry of an odd shape is shown with empty fields (v1 failed); the words for an
// answer that is not JSON are nexus's own.
// One field on one line. v1 kept a newline in a name, which could forge a line of the list; here it is a space.
std::string one_line(const std::string& s) { return clean(s, false); }

std::string who(const JsonValue& author) {
    return one_line(either(either(field(author, "handle"), field(author, "did")), "unknown"));
}

std::string timeline(const JsonValue& answer) {
    std::string out = kBskyBanner;
    const JsonValue::Array& feed = array(answer, "feed");
    if (feed.empty()) out += "\n(no timeline posts)";
    for (const JsonValue& item : feed) {
        const JsonValue& post = object(item, "post");
        const JsonValue& author = object(post, "author");
        const JsonValue& record = object(post, "record");
        const JsonValue& reason = object(item, "reason");
        const std::string name = one_line(field(author, "displayName")), kind = field(reason, "$type");
        constexpr std::string_view kRepost = "#reasonRepost";
        out += "\n- @" + who(author) + (name.empty() ? std::string() : " (" + name + ")");
        if (kind.size() >= kRepost.size() && kind.compare(kind.size() - kRepost.size(), kRepost.size(), kRepost) == 0) {
            out += " [reposted by @" + one_line(field(object(reason, "by"), "handle")) + "]";
        }
        out += " [" + one_line(either(field(record, "createdAt"), field(post, "indexedAt"))) + "] " +
               one_line(field(record, "text")) + "\n  uri=" + one_line(field(post, "uri")) +
               " cid=" + one_line(field(post, "cid"));
    }
    return out;
}

std::string notifications(const JsonValue& answer) {
    std::string out = kBskyBanner;
    const JsonValue::Array& list = array(answer, "notifications");
    if (list.empty()) out += "\n(no notifications)";
    for (const JsonValue& n : list) {
        bool read = true;
        const bool unread = n.get_bool("isRead", read) && !read;
        const std::string text = one_line(field(object(n, "record"), "text")), subject = one_line(field(n, "reasonSubject"));
        out += "\n- " + one_line(either(field(n, "reason"), "unknown")) + (unread ? " *unread*" : "") + " from @" +
               who(object(n, "author")) + " [" + one_line(field(n, "indexedAt")) + "]" +
               (text.empty() ? std::string() : ": " + text) + "\n  uri=" + one_line(field(n, "uri")) +
               " cid=" + one_line(field(n, "cid")) + (subject.empty() ? std::string() : " subject=" + subject);
    }
    return out;
}

}  // namespace

std::size_t bsky_graphemes(std::string_view utf8) {
    std::size_t count = 0;
    bool joined = false;
    for (std::size_t i = 0; i < utf8.size();) {
        const std::size_t n = utf8_step(utf8, i);
        if (n == 0) return utf8.size();
        const std::uint32_t cp = code_point(utf8, i, n);
        i += n;
        if (cp == 0x200Du) joined = true;
        else if (joins_the_last(cp)) continue;
        else if (joined) joined = false;
        else ++count;
    }
    return count;
}

bool validate_bsky_request(const BskyRequest& r, std::string& why) {
    why.clear();
    const auto no = [&why](std::string words) {
        why = std::move(words);
        return false;
    };
    if (names_credential(r.uri) || names_credential(r.cid) || names_credential(r.actor)) return no(kBskyCrossAiRefusal);
    const std::string& a = r.action;
    const bool text = !r.text.empty(), uri = !r.uri.empty(), cid = !r.cid.empty(), actor = !r.actor.empty();
    if (a == "timeline" || a == "notifications") {
        if (text || uri || cid || actor) return no(a + " takes only action and optional limit (1..50).");
        return (r.limit >= 1 && r.limit <= 50) || no("limit must be an integer from 1 to 50.");
    }
    if (a == "post" || a == "reply") {
        if (a == "post" && (uri || cid || actor)) return no("post takes only action and text.");
        if (a == "reply" && actor) return no("reply takes only action, text, uri, and optional cid.");
        if (!text) return no(a + " requires non-empty text.");
        if (r.text.find('\0') != std::string::npos) return no("text cannot contain NUL bytes.");
        if (r.text.size() > kBskyMaxTextBytes) return no("text exceeds 3000 bytes.");
        for (std::size_t i = 0; i < r.text.size();) {
            const std::size_t n = utf8_step(r.text, i);
            if (n == 0) return no("text must be valid UTF-8.");
            i += n;
        }
        if (bsky_graphemes(r.text) > kBskyMaxGraphemes) return no("text exceeds 300 graphemes.");
        if (a == "post") return true;
        if (r.uri.size() <= 5 || r.uri.size() > 512 || !starts_with(r.uri, "at://") || has_control_or_space(r.uri)) {
            return no("reply requires uri starting with at://.");
        }
        return !cid || (r.cid.size() <= 256 && all_of(r.cid, "._:-")) || no("cid must be a valid CID string.");
    }
    if (a == "follow") {
        if (text || uri || cid) return no("follow takes only action and actor.");
        return valid_actor(r.actor) || no("follow requires actor (a Bluesky handle or did:...).");
    }
    return no("Unknown action \"" + clean(replace_invalid_utf8(cut(a, 64)), false) +
              "\": use timeline, notifications, post, reply, or follow.");
}

BskyAnswer BskyClient::run(const BskyAccount& account, const BskyRequest& req, const std::atomic<bool>& cancel,
                           engine::JobPause* pause) const {
    BskyAnswer refused;
    refused.outcome = Outcome::refused;
    if (!validate_bsky_request(req, refused.error)) return refused;
    if (account.seat.empty() || account.secret_name.rfind("BSKY_", 0) != 0 || account.handle.empty() ||
        account.handle.find('@') != std::string::npos || secrets_ == nullptr) {
        refused.error = "Invalid Bluesky credential resolution.";
        return refused;
    }
    Session s(backend_, secrets_, clock_, account, cancel, room_, pause);
    if (!s.open()) return *s.stop;

    JsonValue out;
    const std::string limit = "limit=" + std::to_string(req.limit);
    if (req.action == "timeline") {
        return s.call("GET", "app.bsky.feed.getTimeline", limit, nullptr, out) ? s.answer(timeline(out)) : *s.stop;
    }
    if (req.action == "notifications") {
        return s.call("GET", "app.bsky.notification.listNotifications", limit, nullptr, out)
                   ? s.answer(notifications(out)) : *s.stop;
    }
    const std::string created_at = iso_time(unix_ms_ ? unix_ms_() : 0);
    if (req.action == "follow") {
        const std::string actor = starts_with(req.actor, "@") ? req.actor.substr(1) : req.actor;
        std::string target = actor;
        if (!starts_with(actor, "did:")) {
            if (!s.call("GET", "com.atproto.identity.resolveHandle", "handle=" + percent_encode(actor), nullptr, out)) return *s.stop;
            target = field(out, "did");
        }
        if (!starts_with(target, "did:")) {
            s.fail("Could not resolve actor handle " + actor);
            return *s.stop;
        }
        JsonValue record = strings({{"$type", "app.bsky.graph.follow"}, {"subject", target}, {"createdAt", created_at}});
        if (!create(s, "app.bsky.graph.follow", std::move(record), out)) return *s.stop;
        return s.answer("Followed @" + actor + " (" + one_line(target) + ") on Bluesky as @" + one_line(s.handle) + ": uri=" +
                        one_line(field(out, "uri")));
    }

    JsonValue record = strings({{"$type", "app.bsky.feed.post"}, {"text", req.text}, {"createdAt", created_at}});
    if (req.action == "reply") {
        // The parent's CID when none was given, and its thread's root. With a CID given, v1 replied to the parent
        // alone when the post could not be read.
        std::string parent_cid = req.cid, root_uri = req.uri, root_cid;
        if (!s.call("GET", "app.bsky.feed.getPosts", "uris=" + percent_encode(req.uri), nullptr, out)) {
            if (req.cid.empty() || s.over()) return *s.stop;
            s.stop.reset();
        } else if (const JsonValue::Array& posts = array(out, "posts"); !posts.empty()) {
            if (parent_cid.empty()) parent_cid = field(posts[0], "cid");
            const JsonValue& root = object(object(object(posts[0], "record"), "reply"), "root");
            if (!field(root, "uri").empty() && !field(root, "cid").empty()) {
                root_uri = field(root, "uri");
                root_cid = field(root, "cid");
            }
        }
        if (parent_cid.empty()) {
            s.fail("Could not resolve parent post CID for reply.");
            return *s.stop;
        }
        s.forget(out);
        JsonValue reply = JsonValue::make_object();
        reply.set("root", strings({{"uri", root_uri}, {"cid", root_cid.empty() ? parent_cid : root_cid}}));
        reply.set("parent", strings({{"uri", req.uri}, {"cid", parent_cid}}));
        record.set("reply", std::move(reply));
    }
    if (!add_facets(s, req.text, record)) return *s.stop;
    if (!create(s, "app.bsky.feed.post", std::move(record), out)) return *s.stop;
    return s.answer((req.action == "post" ? "Posted" : "Replied") + std::string(" on Bluesky as @") + one_line(s.handle) +
                    ": uri=" + one_line(field(out, "uri")) + " cid=" + one_line(field(out, "cid")));
}

}  // namespace nexus::app::outbound
