#include "agy_reply.h"

#include "json.h"
#include "provider_refusal.h"

#include <algorithm>
#include <utility>
#include <vector>

namespace nexus::app::drivers {
namespace {

constexpr std::string_view kExecutorError = "agent executor error:";
constexpr std::string_view kWarning = "\xe2\x9a\xa0";   // U+26A0
constexpr std::string_view kVariation = "\xef\xb8\x8f";  // U+FE0F
constexpr std::string_view kQuotaNotices[] = {
    "individual quota reached. please upgrade your subscription to increase your limits.",
    "your ai credits balance is too low to continue.",
};
constexpr std::string_view kVerifyHeads[] = {"verification required", "verify your account to continue"};
constexpr std::size_t kVerifyLimit = 4096;  // VERIFY_NOTICE_LIMIT, in characters
constexpr std::string_view kServedPrefix = "mcp_nexus_project_";

bool space(char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }
bool digit(char c) { return c >= '0' && c <= '9'; }
std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    }
    return out;
}
std::string_view ltrim(std::string_view s) {
    while (!s.empty() && space(s.front())) s.remove_prefix(1);
    return s;
}
std::string_view trim(std::string_view s) {
    s = ltrim(s);
    while (!s.empty() && space(s.back())) s.remove_suffix(1);
    return s;
}
std::string_view without_signs(std::string_view s) {
    while (s.substr(0, 3) == kWarning || s.substr(0, 3) == kVariation) s.remove_prefix(3);
    return s;
}
std::size_t characters(std::string_view s) {
    return static_cast<std::size_t>(
        std::count_if(s.begin(), s.end(), [](char c) { return (static_cast<unsigned char>(c) & 0xc0) != 0x80; }));
}
bool starts(std::string_view s, std::string_view head) { return s.substr(0, head.size()) == head; }
std::string words_only(std::string_view s) {
    std::string out;
    for (std::size_t i = 0; i < s.size();) {
        while (i < s.size() && space(s[i])) ++i;
        std::size_t end = i;
        while (end < s.size() && !space(s[end])) ++end;
        if (end > i) {
            if (!out.empty()) out += ' ';
            out += s.substr(i, end - i);
        }
        i = end;
    }
    return out;
}
std::string first_characters(std::string s, std::size_t limit) {
    std::size_t n = 0;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if ((static_cast<unsigned char>(s[i]) & 0xc0) != 0x80 && n++ == limit) {
            s.resize(i);
            break;
        }
    }
    return s;
}

// The tail a quota notice may have: "  Resets in 1h29m53s.", whole (true), or so far (part).
bool quota_tail(std::string_view low, bool& part) {
    part = true;
    std::size_t i = 0;
    const auto spaces = [&] {
        const std::size_t from = i;
        while (i < low.size() && space(low[i])) ++i;
        return i > from;
    };
    if (low.empty()) return true;
    if (!spaces()) return part = false;
    if (i == low.size()) return true;  // spaces alone: the whole notice when it ends here
    for (const std::string_view w : {std::string_view("resets"), std::string_view("in")}) {
        const std::string_view rest = low.substr(i);
        if (rest.size() < w.size()) {
            part = w.substr(0, rest.size()) == rest;
            return false;
        }
        if (!starts(rest, w)) return part = false;
        i += w.size();
        if (i == low.size()) return false;
        if (!spaces()) return part = false;
        if (i == low.size()) return false;
    }
    int parts = 0;
    while (i < low.size() && digit(low[i])) {
        int digits = 0;
        while (i < low.size() && digit(low[i])) ++digits, ++i;
        if (digits > 5 || ++parts > 4) return part = false;
        (void)spaces();
        if (i == low.size()) return false;
        if (low[i] != 'd' && low[i] != 'h' && low[i] != 'm' && low[i] != 's') return part = false;
        ++i;
        (void)spaces();
    }
    if (parts == 0) return part = false;
    if (i < low.size() && low[i] == '.') ++i;
    (void)spaces();
    return i == low.size() ? true : (part = false);
}

bool whole_quota_notice(std::string_view said) {
    const std::string low = lower(trim(without_signs(trim(said))));
    for (const std::string_view head : kQuotaNotices) {
        bool part = false;
        if (starts(low, head) && quota_tail(std::string_view(low).substr(head.size()), part)) return true;
    }
    return false;
}

bool verification_notice(std::string_view said) {
    if (characters(said) > kVerifyLimit) return false;
    const std::string_view stripped = trim(said);
    if (!starts(stripped, kWarning)) return false;
    const std::string low = lower(trim(without_signs(stripped)));
    return std::any_of(std::begin(kVerifyHeads), std::end(kVerifyHeads),
                       [&](std::string_view head) { return starts(low, head); });
}

// _may_be_antigravity_notice: what is kept back can still become a notice.
bool may_be_notice(std::string_view said) {
    const std::string_view body = ltrim(without_signs(ltrim(said)));
    if (body.empty()) return characters(said) <= 16;
    if (characters(said) - characters(body) > 16) return false;
    const std::string low = lower(body);
    for (const std::string_view head : kVerifyHeads) {
        if (starts(head, low)) return true;
        if (starts(low, head)) return characters(said) <= kVerifyLimit;
    }
    for (const std::string_view head : kQuotaNotices) {
        if (starts(head, low)) return true;
        if (starts(low, head)) {
            const std::string_view tail = std::string_view(low).substr(head.size());
            bool part = false;
            return tail.size() <= 64 && (quota_tail(tail, part) || part);
        }
    }
    return false;
}

// REFUSED_TOOL: the tool agy names in `building toolbox: tool "X" advertises an invalid parameter schema`.
std::optional<std::string> refused_tool(std::string_view said) {
    constexpr std::string_view head = "building toolbox: tool ";
    constexpr std::string_view tail = " advertises an invalid parameter schema";
    for (std::size_t at = said.find(head); at != std::string_view::npos; at = said.find(head, at + 1)) {
        std::string_view rest = said.substr(at + head.size());
        if (!rest.empty() && rest.front() == '"') rest.remove_prefix(1);
        std::size_t n = 0;
        while (n < rest.size() && !space(rest[n]) && rest[n] != '"') ++n;
        if (n == 0) continue;
        const std::string_view name = rest.substr(0, n);
        rest.remove_prefix(n);
        if (!rest.empty() && rest.front() == '"') rest.remove_prefix(1);
        if (starts(rest, tail)) return std::string(name);
    }
    return std::nullopt;
}

// TOOLBOX_LINE: agy's whole first line on a toolbox it could not build; the prompt may stay open after it.
bool toolbox_line(std::string_view said) {
    std::string_view rest = ltrim(said.substr(kExecutorError.size()));
    return starts(rest, "building toolbox:") && rest.find_first_of("\r\n") != std::string_view::npos;
}

proto::Error executor_failure(std::string_view said, std::uint64_t turn) {
    proto::Error error;
    error.turn = turn;
    error.code = proto::ErrorCode::Harness;
    std::vector<std::string_view> lines;
    for (std::size_t i = 0; i < said.size();) {
        const std::size_t end = std::min(said.size(), said.find_first_of("\r\n", i));
        if (const auto line = trim(said.substr(i, end - i)); !line.empty()) lines.push_back(line);
        i = end + 1;
    }
    if (auto tool = refused_tool(said)) {
        if (starts(*tool, kServedPrefix)) tool->erase(0, kServedPrefix.size());
        const std::string why = lines.size() > 1 ? first_characters(words_only(lines.back()), 200) : std::string();
        error.cause = "Antigravity failed the turn: it refused the nexus tool " + *tool +
                      ", whose parameter schema is invalid to agy" + (why.empty() ? "" : " (" + why + ")") +
                      ". No turn can run until that tool's schema is fixed.";
        return error;
    }
    if (antigravity_throttled(said)) return rate_limit_error(Harness::Antigravity, turn);
    error.cause = "Antigravity failed the turn: its agent could not start: " + first_characters(words_only(said), 300);
    return error;
}

// _google_link: an https link to a google.com host that Markdown can carry whole.
std::optional<std::string> google_link(std::string_view value) {
    std::string link;
    for (const char c : value) {
        if (c == '(') link += "%28";
        else if (c == ')') link += "%29";
        else if (digit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                 std::string_view("-._~:/?#[]@!$&'*+,;=%").find(c) != std::string_view::npos) link += c;
        else return std::nullopt;
    }
    constexpr std::string_view scheme = "https://";
    if (link.size() > 4096 || !starts(link, scheme)) return std::nullopt;
    const std::size_t end = std::min(link.size(), link.find_first_of("/?#:@", scheme.size()));
    if (end < link.size() && (link[end] == ':' || link[end] == '@')) return std::nullopt;
    const std::string host = lower(std::string_view(link).substr(scheme.size(), end - scheme.size()));
    constexpr std::string_view google = "google.com";
    if (host.size() < google.size() || host.compare(host.size() - google.size(), google.size(), google) != 0)
        return std::nullopt;
    if (host.size() > google.size() && host[host.size() - google.size() - 1] != '.') return std::nullopt;
    for (const char c : host) {
        if (!digit(c) && !(c >= 'a' && c <= 'z') && c != '-' && c != '.') return std::nullopt;
    }
    return link;
}

std::string plain_words(std::optional<std::string> value, std::string_view otherwise, std::size_t limit = 80) {
    std::string words = words_only(value.value_or(""));
    words.erase(std::remove_if(words.begin(), words.end(),
                               [](char c) { return std::string_view("[]()<>`*_\\").find(c) != std::string_view::npos; }),
                words.end());
    words = trim(first_characters(std::move(words), limit));
    return words.empty() ? std::string(otherwise) : words;
}

struct Verification {
    std::optional<std::string> url;
    std::string link_text = "Verify your account";
    std::string message = "Verify your account to continue.";
    std::optional<std::string> learn;
    std::string learn_text = "Learn more";
};

// validation_details: Google's VALIDATION_REQUIRED in an error body, with or without its outer "error".
std::optional<Verification> verification_of(const JsonValue* error) {
    if (!error || !error->is_object()) return std::nullopt;
    if (const JsonValue* inner = error->get("error"); inner && inner->is_object()) error = inner;
    const JsonValue* list = error->get("details");
    if (!list || !list->as_array()) return std::nullopt;
    const JsonValue* info = nullptr;
    std::vector<std::pair<std::string, std::string>> links;
    for (const auto& d : *list->as_array()) {
        if (!d.is_object()) continue;
        if (!info && d.get_str("reason") == "VALIDATION_REQUIRED") info = &d;
        const JsonValue* help = d.get("links");
        if (!help || !help->as_array()) continue;
        for (const auto& l : *help->as_array()) {
            if (l.is_object()) links.emplace_back(lower(l.get_str("description").value_or("")), l.get_str("url").value_or(""));
        }
    }
    if (!info) return std::nullopt;
    const JsonValue* meta = info->get("metadata");
    const auto said = [&](const char* key) {
        return meta && meta->is_object() ? meta->get_str(key) : std::nullopt;
    };
    Verification v;
    v.url = google_link(said("validation_url").value_or(""));
    v.learn = google_link(said("validation_learn_more_url").value_or(""));
    for (const auto& [what, url] : links) {
        const bool learn = what.find("learn more") != std::string::npos;
        if (learn && !v.learn) v.learn = google_link(url);
        if (!learn && !v.url) v.url = google_link(url);
    }
    auto message = said("validation_error_message");
    if (!message || message->empty()) message = error->get_str("message");
    v.link_text = plain_words(said("validation_url_link_text"), v.link_text);
    v.message = plain_words(std::move(message), v.message, 200);
    v.learn_text = plain_words(said("validation_learn_more_link_text"), v.learn_text);
    return v;
}

// A google.com link in the words themselves (_verification_from).
std::optional<Verification> verification_in(std::string_view words) {
    for (std::size_t at = words.find("https://"); at != std::string_view::npos; at = words.find("https://", at + 1)) {
        std::size_t end = at;
        while (end < words.size() && !space(words[end]) &&
               std::string_view("<>[]()\"'`").find(words[end]) == std::string_view::npos) ++end;
        const auto link = google_link(words.substr(at, end - at));
        if (link && link->find("support.google.com") == std::string::npos) {
            Verification v;
            v.url = link;
            return v;
        }
    }
    return std::nullopt;
}

bool wants_verification(std::string_view low) {
    return low.find("validation_required") != std::string_view::npos ||
           low.find("verify your account to continue") != std::string_view::npos;
}

AgyReply::Said verification_failure(std::string notice, std::uint64_t turn) {
    AgyReply::Said out;
    out.notice = std::move(notice);
    proto::Error error;
    error.turn = turn;
    error.code = proto::ErrorCode::AccountVerification;
    error.cause = "Google requires this Antigravity account to be verified before it answers.";
    error.fix = "Open the Verify your account link shown in this tab, finish the verification in the browser, then send "
                "your message again.";
    out.error = std::move(error);
    return out;
}

// The executor's error can itself be Google's demand (agy logs "... Verify your account to continue."), with the
// sign-in link in it: then it is that, and its words go nowhere.
AgyReply::Said executor_said(std::string_view said, std::uint64_t turn) {
    if (wants_verification(lower(said))) return verification_failure(agy_verification_text(nullptr, said), turn);
    AgyReply::Said out;
    out.error = executor_failure(said, turn);
    return out;
}

} // namespace

std::string agy_verification_text(const JsonValue* details, std::string_view words) {
    auto found = verification_of(details);
    if (!found) {
        JsonValue body;
        if (parse_json(words, body).is_ok()) found = verification_of(&body);
    }
    if (!found) found = verification_in(words);
    const Verification v = found.value_or(Verification{});
    std::string out = std::string(kWarning) +
                      " **Google requires this account to be verified** before Antigravity will answer (Google says: \"" +
                      v.message + "\").\n\n";
    if (v.url) {
        out += "[" + v.link_text + "](" + *v.url +
               ")\n\nOpen the link, finish the verification in your browser, then send your message again.";
    } else {
        out += "Google gave no link nexus could read: open Antigravity, or https://accounts.google.com, signed in as this "
               "account, finish the verification there, then send your message again.";
    }
    if (v.learn) out += "\n\n[" + v.learn_text + "](" + *v.learn + ")";
    return out;
}

std::optional<AgyReply::Said> agy_verification_error(const JsonValue& error, std::uint64_t turn) {
    const JsonValue* data = error.get("data");
    const std::string message = error.get_str("message").value_or("");
    const std::string low = lower(message + " " + (data ? data->dump() : std::string()));
    if (!wants_verification(low)) return std::nullopt;
    const std::string* data_words = data ? data->as_string() : nullptr;
    return verification_failure(
        agy_verification_text(data, data_words ? *data_words : verification_in(message) ? message
                                                             : data ? data->dump() : message), turn);
}

AgyReply::Said AgyReply::release(std::uint64_t turn, std::uint64_t now_ms) {
    Said out;
    std::string text = std::exchange(held_, {});
    holding_ = false;
    if (starts(text, kExecutorError)) {
        return executor_said(text, turn);
    } else if (verification_notice(text)) {
        return verification_failure(agy_verification_text(nullptr, text), turn);
    } else if (whole_quota_notice(text)) {
        out.error = usage_limit_error(turn, reset_in(text, now_ms));
    } else {
        out.text = std::move(text);
    }
    return out;
}

AgyReply::Said AgyReply::chunk(std::string_view piece, std::uint64_t turn, std::uint64_t now_ms) {
    if (!holding_ && starts(ltrim(piece), kWarning)) holding_ = true;
    Said out;
    if (!holding_) {
        // Mid-reply words are the model's, even when they quote the notice whole: only the opening, which release()
        // reads whole, can be none of the model's words.
        out.text = std::string(piece);
        return out;
    }
    held_ += piece;
    if (starts(held_, kExecutorError)) {
        if (refused_tool(held_) || toolbox_line(held_)) return executor_said(std::exchange(held_, {}), turn);
        return out;
    }
    if (starts(kExecutorError, held_) || may_be_notice(held_)) return out;
    return release(turn, now_ms);
}

} // namespace nexus::app::drivers
