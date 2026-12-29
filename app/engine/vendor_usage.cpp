// Codex's and Antigravity's usage, looked up for a person (vendor_usage.h).
#include "app/engine/vendor_usage.h"

#include "app/drivers/login_words.h"
#include "app/engine/claude_usage.h"
#include "app/signin/secrets.h"
#include "app/signin/vendor_login.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <utility>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::engine {
namespace {

using drivers::JsonValue;

constexpr std::size_t kMaxAnswer = 1024 * 1024;
constexpr std::uint64_t kTokenMarginS = 30;     // antigravity_account.py read_oauth_token
constexpr std::size_t kMostModels = 12;         // fetch_cloud_code_quota

VendorUsage failed(std::string why) {
    VendorUsage out;
    out.why = std::move(why);
    return out;
}

int percent(const JsonValue* value) {
    const auto n = value != nullptr && value->is_int() ? value->as_i64() : std::nullopt;
    return n && *n >= 0 && *n <= 100 ? static_cast<int>(*n) : -1;
}

// A harness's program spoken to by lines until its time is up; ended, with all it started, when this goes.
class Program {
public:
    Program(const VendorLook& look, const std::atomic<bool>& cancel)
        : look_(look), cancel_(cancel), until_(std::min(look.clock_ms() + VendorLook::kProgramMs, look.until_ms)) {
        if (!look.launch || look.host == nullptr) {
            why_ = "its program cannot be started";
            return;
        }
        if (const auto st = look.host->spawn(look.launch->spec, look.launch->fds, process_); !st.is_ok()) {
            process_.reset();
            why_ = "its program did not start: " + st.message();
        }
    }
    ~Program() {
        if (process_) (void)process_->terminate(true);
    }
    Program(const Program&) = delete;
    Program& operator=(const Program&) = delete;

    const std::string& why() const { return why_; }
    bool tell(const char* method, JsonValue params) { return say(method, std::move(params), 0); }
    // The whole reply; nothing, and why(), when none came.
    std::optional<JsonValue> ask(const char* method, JsonValue params) {
        const std::int64_t id = ++last_;
        if (!say(method, std::move(params), id)) return std::nullopt;
        for (;;) {
            for (; at_ < lines_.size(); ++at_) {
                JsonValue reply;
                if (!drivers::parse_json(lines_[at_], reply, kMaxAnswer).is_ok() || !reply.is_object()) continue;
                if (reply.get("method") != nullptr || reply.get_i64("id") != std::optional<std::int64_t>(id)) continue;
                ++at_;
                return reply;
            }
            lines_.clear();
            at_ = 0;
            if (eof_) return none("its program ended before it answered");
            if (cancel_.load()) return none("it was cut");
            const std::uint64_t now = look_.clock_ms();
            if (now >= until_) return none("its program did not answer in time");
            const int wait = static_cast<int>(std::min<std::uint64_t>(until_ - now, 100));
            if (const auto st = process_->read_lines(wait, lines_, eof_); !st.is_ok()) return none(st.message());
            // What it says on stderr is not read, as v1's was not: taken, so that it neither blocks nor is kept.
            process_->take_stderr_lines(noise_, over_);
            process_->take_oversized_lines(over_);
            noise_.clear();
            over_.clear();
        }
    }

private:
    std::nullopt_t none(std::string why) {
        why_ = std::move(why);
        return std::nullopt;
    }
    bool say(const char* method, JsonValue params, std::int64_t id) {
        if (!process_) return false;
        JsonValue::Object line;
        line["jsonrpc"] = "2.0";
        if (id != 0) line["id"] = id;
        line["method"] = method;
        line["params"] = std::move(params);
        if (process_->write_line(JsonValue(std::move(line)).dump()).is_ok()) return true;
        why_ = "its program ended before it was asked";
        return false;
    }
    const VendorLook& look_;
    const std::atomic<bool>& cancel_;
    std::uint64_t until_;
    std::unique_ptr<drivers::ProcessHandle> process_;
    std::vector<std::string> lines_;
    std::vector<std::string> noise_;
    std::vector<drivers::proto::OversizedLine> over_;
    std::size_t at_ = 0;
    bool eof_ = false;
    std::int64_t last_ = 0;
    std::string why_;
};

// agy renews its login as it opens a conversation (usage.py _refresh_antigravity_token): one is opened and left.
std::string renew_antigravity(const VendorLook& look, const std::atomic<bool>& cancel) {
    Program program(look, cancel);
    if (!program.why().empty()) return program.why();
    JsonValue::Object hello;
    hello["protocolVersion"] = 1;
    hello["clientCapabilities"] = JsonValue::object();
    if (!program.ask("initialize", JsonValue(std::move(hello)))) return program.why();
    JsonValue::Object room;
    room["cwd"] = look.home + "/room";
    room["mcpServers"] = JsonValue::array();
    return program.ask("session/new", JsonValue(std::move(room))) ? std::string() : program.why();
}

class BearerLease final : public outbound::SecretSource {
public:
    explicit BearerLease(const vault::SecretBytes& token) : token_(token) {}
    bool lease(std::string_view, std::string_view, vault::SecretBytes& out, std::string&) override {
        out = token_;
        return true;
    }

private:
    const vault::SecretBytes& token_;
};

class SystemCloudCodeEndpoint final : public CloudCodeEndpoint {
public:
    SystemCloudCodeEndpoint() : backend_(outbound::make_system_tls_backend(why_)) {}
    Answer post(const std::string& path, const vault::SecretBytes& token, const std::string& body,
                std::uint64_t timeout_ms, const std::atomic<bool>& cancel) override {
        if (!backend_) return {0, {}, why_};
        HttpsCloudCodeEndpoint endpoint(*backend_, [] {
            return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                  std::chrono::steady_clock::now().time_since_epoch())
                                                  .count());
        });
        return endpoint.post(path, token, body, timeout_ms, cancel);
    }

private:
    std::string why_;
    std::unique_ptr<outbound::TlsBackend> backend_;
};

// A time agy wrote: an instant, or a number of seconds or milliseconds. 0 for anything else.
std::uint64_t seconds_of(const JsonValue* value) {
    if (value == nullptr) return 0;
    if (const std::string* text = value->as_string()) return claude_reset_instant(*text);
    const auto n = value->is_number() ? value->as_double() : std::nullopt;
    if (!n || !(*n > 0) || *n > 1e16) return 0;
    return static_cast<std::uint64_t>(*n > 1e11 ? *n / 1000 : *n);
}

// A model's name on one line, as v1 made it: trimmed, and each run of blanks a '-'.
std::string model_name(const std::string& said) {
    std::string out;
    bool blank = false;
    for (const char c : said) {
        if (c == ' ' || (c >= '\t' && c <= '\r')) {
            blank = !out.empty();
            continue;
        }
        if (std::exchange(blank, false)) out.push_back('-');
        out.push_back(c);
    }
    return out;
}

}  // namespace

VendorUsage read_codex_limits(const JsonValue& result) {
    VendorUsage out;
    out.read = true;
    const JsonValue* by_id = result.get("rateLimitsByLimitId");
    const JsonValue* limits = by_id != nullptr && by_id->is_object() ? by_id->get("codex") : nullptr;
    if (limits == nullptr || !limits->is_object()) limits = result.get("rateLimits");
    if (limits == nullptr || !limits->is_object()) return out;
    const JsonValue* id = limits->get("limitId");
    if (id == nullptr || id->is_null() || limits->get_str("limitId") == std::optional<std::string>("codex")) {
        for (const char* key : {"primary", "secondary"}) {
            const JsonValue* row = limits->get(key);
            const int used = row != nullptr && row->is_object() ? percent(row->get("usedPercent")) : -1;
            if (used < 0) continue;
            const auto minutes = row->get_i64("windowDurationMins");
            if (minutes == std::optional<std::int64_t>(10080)) out.weekly = used;
            else if (minutes == std::optional<std::int64_t>(300)) out.short_window = used;
            const auto at = row->get_i64("resetsAt");
            if (used >= 100 && at && *at > 0 && *at <= (std::int64_t{1} << 53))
                out.reset_s = std::max(out.reset_s, static_cast<std::uint64_t>(*at));
        }
    }
    if (const JsonValue* credits = limits->get("credits"); credits != nullptr && credits->is_object())
        out.beyond = credits->get_bool("hasCredits").value_or(false) || credits->get_bool("unlimited").value_or(false);
    return out;
}

VendorUsage read_antigravity_quota(const JsonValue& quota) {
    VendorUsage out;
    out.read = true;
    out.beyond = true;      // drivers::usage_has_fallback: Antigravity's accounts always do
    const JsonValue* rows = quota.get("buckets");
    if (rows == nullptr || rows->as_array() == nullptr) return out;
    std::map<std::string, drivers::proto::Quota> by_model;
    for (const JsonValue& row : *rows->as_array()) {
        if (!row.is_object() || row.get_bool("disabled").value_or(false)) continue;
        const JsonValue* left = row.get("remainingFraction");
        const auto fraction = left != nullptr && left->is_number() ? left->as_double() : std::nullopt;
        if (!fraction || std::isnan(*fraction)) continue;
        drivers::proto::Quota q;
        q.minutes = 300;
        q.used_percent = static_cast<unsigned>(std::lround((1.0 - std::clamp(*fraction, 0.0, 1.0)) * 100.0));
        q.model = model_name(row.get_str("modelId").value_or(""));
        q.resets_at = seconds_of(row.get("resetTime"));
        const auto [it, fresh] = by_model.emplace(q.model, q);
        if (!fresh && std::pair(q.used_percent, q.resets_at) > std::pair(it->second.used_percent, it->second.resets_at))
            it->second = q;
    }
    for (auto& [model, q] : by_model) out.models.push_back(std::move(q));
    std::stable_sort(out.models.begin(), out.models.end(),
                     [](const auto& a, const auto& b) { return a.used_percent > b.used_percent; });
    if (out.models.size() > kMostModels) out.models.resize(kMostModels);
    for (const auto& q : out.models) {
        if (q.used_percent >= 100) out.reset_s = std::max(out.reset_s, q.resets_at.value_or(0));
    }
    return out;
}

AntigravityToken read_antigravity_token(const std::string& home, std::uint64_t now_s) {
    AntigravityToken out;
#if defined(_WIN32)
    (void)home;
    (void)now_s;
#else
    const auto file = signin::vendor_login_file("antigravity");
    if (!file) return out;
    // Each directory from the one above it, no link followed (antigravity_account.py _directory, _read_grant_record).
    int at = ::open(home.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    for (const std::string& name : file->dirs) {
        const int next = at < 0 ? -1 : ::openat(at, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (at >= 0) ::close(at);
        at = next;
    }
    const int fd = at < 0 ? -1 : ::openat(at, file->name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (at >= 0) ::close(at);
    if (fd < 0) return out;
    struct stat info {};
    std::string raw;
    if (::fstat(fd, &info) == 0 && S_ISREG(info.st_mode) && info.st_uid == ::geteuid() && info.st_nlink == 1 &&
        (info.st_mode & 022) == 0 && info.st_size > 0 && info.st_size <= static_cast<off_t>(signin::kLoginFileBytes)) {
        raw.resize(static_cast<std::size_t>(info.st_size));
        std::size_t got = 0;
        for (ssize_t n = 0; got < raw.size() && (n = ::read(fd, raw.data() + got, raw.size() - got)) > 0;)
            got += static_cast<std::size_t>(n);
        raw.resize(got);
    }
    ::close(fd);
    JsonValue doc;
    if (drivers::parse_json(raw, doc, signin::kLoginFileBytes).is_ok() && doc.is_object()) {
        const JsonValue* record = doc.get("token");
        if (record == nullptr) record = &doc;   // older versions wrote it with no envelope
        const JsonValue* token = record->is_object() ? record->get("access_token") : nullptr;
        if (token != nullptr && token->as_string() != nullptr && !token->as_string()->empty()) {
            out.token = vault::SecretBytes(std::string_view(*token->as_string()));
            out.ended = false;
            for (const char* key : {"expiry", "expires_at", "expiry_date"}) {
                const std::uint64_t end = seconds_of(record->get(key));
                out.ended = out.ended || (end != 0 && end <= now_s + kTokenMarginS);
            }
        }
    }
    // The document's own strings hold the login too.
    const std::function<void(JsonValue&)> wipe = [&](JsonValue& v) {
        if (auto* text = std::get_if<std::string>(&v.data)) signin::wipeBytes(*text);
        if (auto* object = v.as_object_mut()) for (auto& [key, value] : *object) wipe(value);
        if (auto* array = std::get_if<JsonValue::Array>(&v.data)) for (JsonValue& value : *array) wipe(value);
    };
    wipe(doc);
    signin::wipeBytes(raw);
#endif
    return out;
}

CloudCodeEndpoint::Answer HttpsCloudCodeEndpoint::post(const std::string& path, const vault::SecretBytes& token,
                                                       const std::string& body, std::uint64_t timeout_ms,
                                                       const std::atomic<bool>& cancel) {
    BearerLease lease(token);
    outbound::HttpsClient client(backend_, &lease, clock_);
    outbound::HttpsCall call;
    call.method = "POST";
    call.url = base_ + path;
    call.headers = {{"Content-Type", "application/json"}, {"User-Agent", "antigravity"}};
    call.body = body;
    outbound::Credential credential;
    credential.seat = "server";
    credential.name = "access-token";
    credential.prefix = "Bearer ";
    call.credential = std::move(credential);
    call.timeout_ms = timeout_ms;
    call.max_response_bytes = kMaxAnswer;
    outbound::HttpsAnswer got = client.call(call, cancel);
    if (got.outcome != outbound::Outcome::ok) return {0, {}, std::move(got.error)};
    return {got.status, std::move(got.body), {}};
}

std::shared_ptr<CloudCodeEndpoint> make_system_cloud_code_endpoint() { return std::make_shared<SystemCloudCodeEndpoint>(); }

VendorUsage look_codex(const VendorLook& look, const std::atomic<bool>& cancel) {
    Program program(look, cancel);
    if (!program.why().empty()) return failed(program.why());
    JsonValue::Object client;
    client["name"] = "nexus";
    client["version"] = "1";
    JsonValue::Object capabilities;
    capabilities["experimentalApi"] = true;
    JsonValue::Object hello;
    hello["clientInfo"] = JsonValue(std::move(client));
    hello["capabilities"] = JsonValue(std::move(capabilities));
    JsonValue::Object who;
    who["refreshToken"] = false;
    if (!program.ask("initialize", JsonValue(std::move(hello))) || !program.tell("initialized", JsonValue::object()))
        return failed(program.why());
    const auto account = program.ask("account/read", JsonValue(std::move(who)));
    if (!account) return failed(program.why());
    if (const auto refused = drivers::codex_account_answer(*account, std::nullopt)) return failed(refused->cause);
    const auto limits = program.ask("account/rateLimits/read", JsonValue::object());
    if (!limits) return failed(program.why());
    const JsonValue* result = limits->get("result");
    return result != nullptr && result->is_object() ? read_codex_limits(*result) : failed("Codex did not give its limits");
}

VendorUsage look_antigravity(const VendorLook& look, const std::atomic<bool>& cancel) {
    if (!look.cloud) return failed("no endpoint");
    const bool renews = look.launch != nullptr;
    const std::string not_renewed = renews ? renew_antigravity(look, cancel) : std::string();
    const AntigravityToken login = read_antigravity_token(look.home, look.now_s);
    const auto end = [&](std::string why, bool login_at_fault) {
        VendorUsage out = failed(std::move(why));
        out.renew = login_at_fault && !renews;
        if (login_at_fault && !not_renewed.empty()) out.why += ", and not renewed: " + not_renewed;
        return out;
    };
    if (login.token.empty()) return end("it has no login that can be read", true);
    if (login.ended && !renews) return end("its login has ended", true);
    std::string why;
    bool refused = false;
    // One answer's object; nothing, and why, when there is none.
    const auto ask = [&](const char* path, const std::string& body) -> std::optional<JsonValue> {
        const std::uint64_t now = look.clock_ms();
        if (now >= look.until_ms || cancel.load()) {
            why = now >= look.until_ms ? "timed out" : "it was cut";
            return std::nullopt;
        }
        const CloudCodeEndpoint::Answer got =
            look.cloud->post(path, login.token, body, std::min(VendorLook::kCallMs, look.until_ms - now), cancel);
        JsonValue doc;
        if (got.status == 200 && drivers::parse_json(got.body, doc, kMaxAnswer).is_ok() && doc.is_object()) return doc;
        // An account Google wants verified is refused the same way with any token.
        const bool verify = got.status == 403 && got.body.find("VALIDATION_REQUIRED") != std::string::npos;
        refused = !verify && (got.status == 401 || got.status == 403);
        why = got.status == 0 ? got.why
            : verify ? "Google requires this account to be verified in the browser"
            : got.status == 200 ? "unreadable"
                                : "refused (HTTP " + std::to_string(got.status) + ")";
        return std::nullopt;
    };
    const auto load = ask("/v1internal:loadCodeAssist",
                          R"({"metadata":{"ideType":"IDE_UNSPECIFIED","platform":"PLATFORM_UNSPECIFIED","pluginType":"GEMINI"}})");
    if (!load) return end(why, refused);
    const JsonValue* project = load->get("cloudaicompanionProject");
    if (project != nullptr && project->is_object()) project = project->get("id");
    JsonValue::Object body;
    if (project != nullptr && project->as_string() != nullptr && !project->as_string()->empty()) body["project"] = *project;
    const auto quota = ask("/v1internal:retrieveUserQuota", JsonValue(std::move(body)).dump());
    return quota ? read_antigravity_quota(*quota) : end(why, refused);
}

}  // namespace nexus::app::engine
