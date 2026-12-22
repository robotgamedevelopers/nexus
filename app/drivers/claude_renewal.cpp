#include "claude_renewal.h"

#include "json.h"

#include <cmath>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::drivers::claude_renewal {

namespace {

namespace fs = std::filesystem;

constexpr std::string_view kAnchor = "{BASE_API_URL:\"https://api.anthropic.com\"";
constexpr std::string_view kBaseKey = "BASE_API_URL:";
constexpr std::string_view kTokenKey = "TOKEN_URL:\"";
constexpr std::string_view kClientKey = "CLIENT_ID:\"";
constexpr std::size_t kSourceWindow = 8192;
constexpr std::size_t kMaxHost = 200;

bool host_char(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-';
}

bool lower_hex(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }

// Each value of `[{,]TOKEN_URL:"(https://[A-Za-z0-9.-]{1,200}/v1/oauth/token)"` in `w` (v1 TOKEN_URL). The host
// class holds no `/`, so the host is the whole run of host characters after `https://`.
std::vector<std::string_view> token_urls(std::string_view w) {
    std::vector<std::string_view> found;
    constexpr std::string_view scheme = "https://";
    constexpr std::string_view path = "/v1/oauth/token\"";
    for (std::size_t at = w.find(kTokenKey); at != std::string_view::npos; at = w.find(kTokenKey, at + 1)) {
        if (at == 0 || (w[at - 1] != '{' && w[at - 1] != ',')) continue;
        const std::size_t value = at + kTokenKey.size();
        if (w.substr(value, scheme.size()) != scheme) continue;
        std::size_t end = value + scheme.size();
        while (end < w.size() && host_char(w[end])) ++end;
        const std::size_t host = end - (value + scheme.size());
        if (host < 1 || host > kMaxHost || w.substr(end, path.size()) != path) continue;
        found.push_back(w.substr(value, end + path.size() - 1 - value));
    }
    return found;
}

// Each value of `[{,]CLIENT_ID:"([0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12})"` in `w` (v1 CLIENT_ID).
std::vector<std::string_view> client_ids(std::string_view w) {
    std::vector<std::string_view> found;
    constexpr std::size_t groups[] = {8, 4, 4, 4, 12};
    for (std::size_t at = w.find(kClientKey); at != std::string_view::npos; at = w.find(kClientKey, at + 1)) {
        if (at == 0 || (w[at - 1] != '{' && w[at - 1] != ',')) continue;
        const std::size_t value = at + kClientKey.size();
        std::size_t p = value;
        bool whole = true;
        for (std::size_t g = 0; g < 5 && whole; ++g) {
            if (g > 0) {
                if (p >= w.size() || w[p] != '-') whole = false;
                ++p;
            }
            for (std::size_t i = 0; i < groups[g] && whole; ++i, ++p) {
                if (p >= w.size() || !lower_hex(w[p])) whole = false;
            }
        }
        if (!whole || p >= w.size() || w[p] != '"') continue;
        found.push_back(w.substr(value, p - value));
    }
    return found;
}

// Whether `value` is in `m` exactly once. The bytes beside it are never read (Claude Code 2.1.353).
bool once(std::string_view m, std::string_view value) {
    const std::size_t at = m.find(value);
    return at != std::string_view::npos && m.find(value, at + 1) == std::string_view::npos;
}

std::optional<std::pair<std::string_view, std::string_view>> source_settings(std::string_view window) {
    const std::size_t following = window.find(kBaseKey, kAnchor.size());
    if (following != std::string_view::npos && following > 0) window = window.substr(0, following);
    const auto urls = token_urls(window);
    const auto ids = client_ids(window);
    if (urls.size() != 1 || ids.size() != 1) return std::nullopt;
    return std::make_pair(urls[0], ids[0]);
}

std::optional<std::pair<std::string_view, std::string_view>> pooled_settings(std::string_view m) {
    if (m.find(kTokenKey) != std::string_view::npos || m.find(kClientKey) != std::string_view::npos) {
        return std::nullopt;
    }
    if (!once(m, kKnownTokenUrl) || !once(m, kKnownClientId)) return std::nullopt;
    return std::make_pair(kKnownTokenUrl, kKnownClientId);
}

bool ends_with(std::string_view s, std::string_view tail) {
    return s.size() >= tail.size() && s.substr(s.size() - tail.size()) == tail;
}

bool truthy(const JsonValue& v) {
    if (v.is_null()) return false;
    if (const auto b = v.as_bool()) return *b;
    if (const auto d = v.as_double()) return *d != 0.0;
    if (const auto* s = v.as_string()) return !s->empty();
    if (const auto* a = v.as_array()) return !a->empty();
    if (const auto* o = v.as_object()) return !o->empty();
    return false;
}

} // namespace

bool on_claude_hosts(std::string_view url) {
    constexpr std::string_view scheme = "https://";
    if (url.substr(0, scheme.size()) != scheme) return false;
    std::string_view netloc = url.substr(scheme.size());
    const std::size_t end = netloc.find_first_of("/?#");
    if (end != std::string_view::npos) netloc = netloc.substr(0, end);
    // A user part or a port (v1: no username, port None) is refused, and so is anything that is not a host name.
    if (netloc.empty() || netloc.find_first_of("@:[]") != std::string_view::npos) return false;
    std::string host;
    host.reserve(netloc.size());
    for (const char c : netloc) host.push_back((c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c);
    return host == "claude.ai" || ends_with(host, ".claude.com") || ends_with(host, ".anthropic.com");
}

std::optional<OAuthSettings> read_claude_oauth_settings(std::string_view m) {
    std::optional<std::pair<std::string_view, std::string_view>> pair;
    const std::size_t at = m.find(kAnchor);
    if (at == std::string_view::npos) {
        pair = pooled_settings(m);
    } else if (m.find(kAnchor, at + 1) != std::string_view::npos) {
        return std::nullopt;
    } else {
        pair = source_settings(m.substr(at, kSourceWindow));
    }
    if (!pair || !on_claude_hosts(pair->first)) return std::nullopt;
    return OAuthSettings{std::string(pair->first), std::string(pair->second)};
}

std::optional<OAuthSettings> read_claude_oauth_settings_at(const std::string& program, std::uint64_t max_bytes) {
#if defined(_WIN32)
    // One open; the size the open file has, never a path checked and then opened again.
    std::ifstream in(fs::path(program), std::ios::binary | std::ios::ate);
    if (!in) return std::nullopt;
    const std::streamoff size = in.tellg();
    if (size <= 0 || static_cast<std::uint64_t>(size) > max_bytes) return std::nullopt;
    std::string file(static_cast<std::size_t>(size), '\0');
    in.seekg(0);
    if (!in.read(file.data(), size) || in.gcount() != size) return std::nullopt;
    return read_claude_oauth_settings(file);
#else
    // One open (links followed, as the CLI is run), non-blocking so that a FIFO or a device never waits for a writer;
    // then what that very descriptor is: a regular file of 1 to max_bytes bytes, mapped as v1 maps it. An empty file
    // cannot be mapped (v1 refuses it too).
    const int fd = ::open(program.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return std::nullopt;
    struct stat st {};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
        static_cast<std::uint64_t>(st.st_size) > max_bytes) {
        ::close(fd);
        return std::nullopt;
    }
    const std::size_t size = static_cast<std::size_t>(st.st_size);
    void* map = ::mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
    ::close(fd);
    if (map == MAP_FAILED) return std::nullopt;
    std::optional<OAuthSettings> settings =
        read_claude_oauth_settings(std::string_view(static_cast<const char*>(map), size));
    ::munmap(map, size);
    return settings;
#endif
}

bool renewal_due(const DueInput& in) {
    const double end = in.expires_at_ms;
    double obtained = end - kAssumedLifeMs;
    if (in.obtained_at_ms && std::isfinite(*in.obtained_at_ms) && *in.obtained_at_ms < end) {
        obtained = *in.obtained_at_ms;
    }
    // Ended, for a driver: renewed whatever runs (a running Claude's token is ending anyway).
    if (in.now_ms >= end - kAccessMarginMs) return true;
    // A turn holds this access token, and a renewal ends the token it replaces.
    if (in.busy) return false;
    return in.forced || in.now_ms >= obtained + (end - obtained) * kRenewAt;
}

Answer classify_token_answer(int status, std::string_view body) {
    if (status == 200) return Answer::Granted;
    // The JSON parser here is strict (RFC 8259: no duplicate keys, no NaN): a body v1's json.loads takes, such as an
    // invalid_grant answer with a key twice, is no reply here, so a 400 or 401 that v1 called Revoked is Refused. That
    // is the safe side: refused spends nothing and asks no sign-in; the next run sends the request again.
    JsonValue reply;
    const bool parsed = parse_json(body, reply).is_ok() && reply.is_object();
    std::optional<std::string> error;
    if (parsed) {
        if (const JsonValue* e = reply.get("error")) {
            if (const auto* s = e->as_string()) {
                error = *s;
            } else if (e->is_object()) {
                error = e->get_str("type");
            }
        }
    }
    const JsonValue* uri = parsed ? reply.get("error_uri") : nullptr;
    if ((status == 400 || status == 401) && error && *error == "invalid_grant" && !(uri && truthy(*uri))) {
        return Answer::Revoked;
    }
    if ((status >= 400 && status < 500) || status == 503) return Answer::Refused;
    return Answer::Unknown;
}

std::string_view answer_name(Answer a) {
    switch (a) {
        case Answer::Granted: return "granted";
        case Answer::Revoked: return "revoked";
        case Answer::Refused: return "refused";
        case Answer::Unknown: return "unknown";
    }
    return "unknown";
}

UpdatePorts with_claude_renewal_check(UpdatePorts ports) {
    if (!ports.run_canary) return ports;
    auto inner = std::move(ports.run_canary);
    ports.run_canary = [inner = std::move(inner)](const std::string& harness, const std::string& candidate_program,
                                                  std::vector<CanaryAiResult>& ais) -> Status {
        Status rows = inner(harness, candidate_program, ais);
        if (harness != "claude") return rows;
        if (!read_claude_oauth_settings_at(candidate_program)) {
            return Status::refused("claude-renewal-settings: the candidate's sign-in renewal settings are unreadable");
        }
        return rows;
    };
    ports.claude_renewal_checked = ClaudeRenewalSeal(0);
    return ports;
}

} // namespace nexus::app::drivers::claude_renewal
