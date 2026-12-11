#include "edges/edges.h"
#include "edges/audit_gate.h"

#include <cctype>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <map>
#include <sstream>

namespace nexus::app::edges {

namespace {

enum class JKind { null_v, bool_v, num_v, str_v, arr_v, obj_v };

struct JsonVal {
    JKind kind = JKind::null_v;
    bool b = false;
    double num = 0.0;
    std::string str;
    std::vector<JsonVal> arr;
    std::map<std::string, JsonVal> obj;

    const JsonVal* get(const std::string& k) const {
        if (kind != JKind::obj_v) return nullptr;
        auto it = obj.find(k);
        return it == obj.end() ? nullptr : &it->second;
    }
    std::string get_str(const std::string& k, const std::string& def = {}) const {
        const JsonVal* v = get(k);
        return (v != nullptr && v->kind == JKind::str_v) ? v->str : def;
    }
    int get_int(const std::string& k, int def = 0) const {
        const JsonVal* v = get(k);
        if (v == nullptr || v->kind != JKind::num_v || !std::isfinite(v->num)) return def;
        if (v->num <= static_cast<double>(std::numeric_limits<int>::min())) return std::numeric_limits<int>::min();
        if (v->num >= static_cast<double>(std::numeric_limits<int>::max())) return std::numeric_limits<int>::max();
        return static_cast<int>(v->num);
    }
    bool get_bool(const std::string& k, bool def = false) const {
        const JsonVal* v = get(k);
        return (v != nullptr && v->kind == JKind::bool_v) ? v->b : def;
    }
};

class JsonParser {
public:
    explicit JsonParser(const std::string& src) : s_(src) {}
    bool parse(JsonVal& out) {
        skip_ws();
        if (!parse_val(out, 0)) return false;
        skip_ws();
        return i_ == s_.size();
    }

private:
    const std::string& s_;
    std::size_t i_ = 0;

    void skip_ws() {
        while (i_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[i_]))) ++i_;
    }
    bool consume(char c) {
        skip_ws();
        if (i_ < s_.size() && s_[i_] == c) { ++i_; return true; }
        return false;
    }
    bool parse_str(std::string& out) {
        skip_ws();
        if (i_ >= s_.size() || s_[i_] != '"') return false;
        ++i_;
        out.clear();
        while (i_ < s_.size()) {
            const char c = s_[i_++];
            if (c == '"') return true;
            if (c == '\\') {
                if (i_ >= s_.size()) return false;
                const char e = s_[i_++];
                switch (e) {
                    case '"': out += '"'; break;
                    case '\\': out += '\\'; break;
                    case '/': out += '/'; break;
                    case 'n': out += '\n'; break;
                    case 'r': out += '\r'; break;
                    case 't': out += '\t'; break;
                    default: out += e; break;
                }
            } else {
                if (static_cast<unsigned char>(c) < 0x20) return false;
                out += c;
            }
        }
        return false;
    }
    bool parse_val(JsonVal& out, int depth) {
        if (depth > 32) return false;
        skip_ws();
        if (i_ >= s_.size()) return false;
        const char c = s_[i_];
        if (c == '"') {
            out = JsonVal{}; out.kind = JKind::str_v;
            return parse_str(out.str);
        }
        if (c == '{') {
            ++i_;
            out = JsonVal{}; out.kind = JKind::obj_v;
            if (consume('}')) return true;
            for (;;) {
                std::string key;
                if (!parse_str(key) || !consume(':')) return false;
                JsonVal val;
                if (!parse_val(val, depth + 1)) return false;
                out.obj[std::move(key)] = std::move(val);
                if (consume('}')) return true;
                if (!consume(',')) return false;
            }
        }
        if (c == '[') {
            ++i_;
            out = JsonVal{}; out.kind = JKind::arr_v;
            if (consume(']')) return true;
            for (;;) {
                JsonVal val;
                if (!parse_val(val, depth + 1)) return false;
                out.arr.push_back(std::move(val));
                if (consume(']')) return true;
                if (!consume(',')) return false;
            }
        }
        if (s_.compare(i_, 4, "true") == 0) { i_ += 4; out = JsonVal{}; out.kind = JKind::bool_v; out.b = true; return true; }
        if (s_.compare(i_, 5, "false") == 0) { i_ += 5; out = JsonVal{}; out.kind = JKind::bool_v; out.b = false; return true; }
        if (s_.compare(i_, 4, "null") == 0) { i_ += 4; out = JsonVal{}; out.kind = JKind::null_v; return true; }
        if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) {
            std::size_t start = i_;
            if (s_[i_] == '-') ++i_;
            if (i_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[i_]))) return false;
            while (i_ < s_.size()) {
                const auto uc = static_cast<unsigned char>(s_[i_]);
                if (std::isdigit(uc) || s_[i_] == '.' || s_[i_] == 'e' || s_[i_] == 'E' ||
                    s_[i_] == '+' || s_[i_] == '-') {
                    ++i_;
                } else {
                    break;
                }
            }
            const std::string tok = s_.substr(start, i_ - start);
            char* endp = nullptr;
            const double val = std::strtod(tok.c_str(), &endp);
            if (endp != tok.c_str() + tok.size() || !std::isfinite(val)) return false;
            out = JsonVal{};
            out.kind = JKind::num_v;
            out.num = val;
            return true;
        }
        return false;
    }
};

std::string json_escape(const std::string& s) {
    std::string out = "\"";
    for (char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default: out += c; break;
        }
    }
    out += "\"";
    return out;
}

std::string lower_ascii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool check_forge_domain(const std::vector<DomainGrant>& grants, const CallerIdentity& caller,
                        const RepoRef& repo, std::string& why) {
    if (caller.principal.empty() || !repo.valid()) {
        why = "forge: caller and valid <org>/<repo> are required";
        return false;
    }
    const std::string org = lower_ascii(repo.org);
    bool found = false;
    AccessDomain dom = AccessDomain::robot;
    for (const DomainGrant& g : grants) {
        if (lower_ascii(g.org) == org) { dom = g.domain; found = true; break; }
    }
    if (!found) {
        why = "forge: ungranted org '" + repo.org + "'";
        return false;
    }
    if (dom == AccessDomain::mas && caller.owner != AiOwner::glenn) {
        why = "forge: non-glenn owner denied mas-bandwidth";
        return false;
    }
    return true;
}

PullRequestInfo pr_from_json(const JsonVal& j) {
    PullRequestInfo info;
    info.number = j.get_int("number");
    info.url = j.get_str("html_url");
    info.state = j.get_str("state");
    info.title = j.get_str("title");
    if (const JsonVal* mr = j.get("mergeable")) {
        info.mergeable = (mr->kind == JKind::bool_v) ? mr->b : true;
    }
    if (const JsonVal* h = j.get("head")) {
        info.head_ref = h->get_str("ref");
        info.head_sha = h->get_str("sha");
    }
    if (const JsonVal* b = j.get("base")) {
        info.base_ref = b->get_str("ref");
    }
    return info;
}

bool is_valid_https_base_url(const std::string& url, std::string& why) {
    if (url.size() <= 8) {
        why = "api_base_url must use https:// with a non-empty host";
        return false;
    }
    for (char ch : url) {
        const auto c = static_cast<unsigned char>(ch);
        if (c <= 0x20 || c == 0x7f) {
            why = "api_base_url contains whitespace or control characters";
            return false;
        }
    }
    std::string scheme = url.substr(0, 8);
    for (char& ch : scheme) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    if (scheme != "https://") {
        why = "non-HTTPS api_base_url refused before sending credentials";
        return false;
    }
    if (url[8] == '/' || url[8] == '?' || url[8] == '#') {
        why = "api_base_url missing host";
        return false;
    }
    return true;
}

const char* merge_method_name(MergeMethod m) {
    switch (m) {
        case MergeMethod::merge: return "merge";
        case MergeMethod::squash: return "squash";
        case MergeMethod::rebase: return "rebase";
    }
    return "squash";
}

}  // namespace

Status PqHttpsClient::open_verified_session(const std::string& url, const PqTlsPolicy& policy,
                                            TlsHandshakeInfo& out_tls,
                                            std::unique_ptr<Session>& out_session) {
    std::string why;
    if (!is_valid_https_base_url(url, why)) {
        return Status{Code::invalid, 0, "pq-tls: " + why};
    }
    out_tls = TlsHandshakeInfo{};
    out_session.reset();
    Status cs = connect_and_handshake(url, policy, out_tls, out_session);
    if (!cs.ok()) {
        out_session.reset();
        return cs;
    }
    if (!out_session) {
        return Status{Code::invalid, 0, "pq-tls: transport returned null session after handshake"};
    }
    if (!validate_pq_tls_handshake(out_tls, policy, why)) {
        out_session.reset();
        return Status{Code::invalid, 0, "forge pq-tls: classical or non-PQ TLS refused (" + why + ")"};
    }
    return Status{};
}

Status PqHttpsClient::finish_on_verified_session(Session& session, const TlsHandshakeInfo& handshake_tls,
                                                 const HttpRequest& req, HttpResponse& resp) {
    Status ss = send_on_session(session, req, resp);
    if (!ss.ok()) return ss;
    if (resp.tls.tls_version.empty()) resp.tls = handshake_tls;
    std::string why;
    if (!validate_pq_tls_handshake(resp.tls, req.tls_policy, why)) {
        return Status{Code::invalid, 0, "forge pq-tls: classical or non-PQ TLS refused (" + why + ")"};
    }
    return Status{};
}

Status PqHttpsClient::request(const HttpRequest& req, HttpResponse& resp) {
    TlsHandshakeInfo tls;
    std::unique_ptr<Session> session;
    Status os = open_verified_session(req.url, req.tls_policy, tls, session);
    if (!os.ok()) return os;
    return finish_on_verified_session(*session, tls, req, resp);
}

ForgeClient::ForgeClient(PqHttpsClient& http, ForgeCredentialProvider& creds, AuditLog& audit,
                         ForgeConfig cfg, const Redactor* redactor)
    : http_(http), creds_(creds), audit_(audit), cfg_(std::move(cfg)), redactor_(redactor) {}

Status ForgeClient::call_json(const CallerIdentity& caller, const RepoRef& repo, const std::string& audit_op,
                              const std::string& method, const std::string& path, const std::string& body,
                              HttpResponse& out) {
    std::string why;
    if (!check_forge_domain(cfg_.domain_grants, caller, repo, why)) {
        const Status au =
            audit_.record(AuditKind::capability_refused, caller.principal, "forge:" + audit_op, "refused", why);
        return audit_gate::refused(Status{Code::invalid, 0, why}, au);
    }

    if (!is_valid_https_base_url(cfg_.api_base_url, why)) {
        const Status au = audit_.record(AuditKind::capability_refused, caller.principal, "forge:tls", "refused", why);
        return audit_gate::refused(Status{Code::invalid, 0, "forge tls: " + why}, au);
    }

    // create_pr writes its intent under "forge:pr#new" before connecting; the refusals that can follow that intent (a
    // credential, the PQ handshake, the transport, the HTTP answer) are written under the same subject, so they pair
    // with it, with the check they were named by first in their detail.
    const bool paired = audit_op == "create_pr";
    const auto subject_for = [&](const std::string& own) { return paired ? std::string("forge:pr#new") : own; };
    const auto detail_for = [&](const std::string& own, const std::string& detail) {
        return paired ? own + ": " + detail : detail;
    };

    const std::string full_url = cfg_.api_base_url + path;
    Redactor red;
    if (redactor_ != nullptr) {
        red.set_scrubber([r = redactor_](std::string_view sv) { return r->redact(std::string(sv)); });
    }
    bool cred_failed = false;
    Status hs = http_.request_after_tls(
        full_url, cfg_.tls_policy,
        [&](HttpRequest& req) -> Status {
            std::string token;
            Status cs = creds_.token_for(caller, repo, token);
            if (!cs.ok() || token.empty()) {
                cred_failed = true;
                const Status au =
                    audit_.record(AuditKind::capability_refused, caller.principal, subject_for("forge:cred"), "refused",
                                  detail_for("forge:cred", cs.ok() ? "empty token" : cs.what));
                return audit_gate::refused(cs.ok() ? Status{Code::invalid, 0, "forge: missing credential token"} : cs,
                                           au);
            }
            red.add_secret(token);
            req.method = method;
            req.headers.push_back({"Accept", "application/vnd.github+json"});
            req.headers.push_back({"Authorization", "Bearer " + token});
            req.headers.push_back({"Content-Type", "application/json"});
            req.body = body;
            // Scrub temporary credential copy promptly from caller local before external processing.
            token.assign(token.size(), '\0');
            return Status{};
        },
        out);
    if (!hs.ok()) {
        if (cred_failed) return hs;
        const bool is_tls_refusal = (hs.code == Code::invalid && hs.what.find("pq-tls") != std::string::npos);
        const std::string own = is_tls_refusal ? "forge:pq-tls" : ("forge:" + audit_op);
        const Status au = audit_.record(is_tls_refusal ? AuditKind::capability_refused : AuditKind::job_exit,
                                        caller.principal, subject_for(own),
                                        is_tls_refusal ? "refused" : "transport_error",
                                        detail_for(own, red.redact(hs.what)));
        return audit_gate::refused(Status{hs.code, hs.os_error, red.redact(hs.what)}, au);
    }

    if (!validate_pq_tls_handshake(out.tls, cfg_.tls_policy, why)) {
        const Status au = audit_.record(AuditKind::capability_refused, caller.principal, subject_for("forge:pq-tls"),
                                        "refused", detail_for("forge:pq-tls", why));
        return audit_gate::refused(
            Status{Code::invalid, 0, "forge pq-tls: classical or non-PQ TLS refused (" + why + ")"}, au);
    }

    if (out.status_code < 200 || out.status_code >= 300) {
        const std::string cleaned = red.redact(out.body);
        const Status au = audit_.record(AuditKind::job_exit, caller.principal, subject_for("forge:" + audit_op),
                                        "http_" + std::to_string(out.status_code),
                                        detail_for("forge:" + audit_op, cleaned.substr(0, 120)));
        return audit_gate::refused(
            Status{Code::os, out.status_code,
                   "forge " + audit_op + " http " + std::to_string(out.status_code) + ": " + cleaned},
            au);
    }
    out.body = red.redact(out.body);
    return Status{};
}

Status ForgeClient::create_pr(const CallerIdentity& caller, const CreatePrRequest& req, PullRequestInfo& out) {
    out = PullRequestInfo{};
    if (req.title.empty() || !is_safe_git_ref(req.head) || !is_safe_git_ref(req.base)) {
        return Status{Code::invalid, 0, "forge create_pr: title, head, and base are required"};
    }
    std::ostringstream oss;
    oss << "{\"title\":" << json_escape(req.title)
        << ",\"body\":" << json_escape(req.body)
        << ",\"head\":" << json_escape(req.head)
        << ",\"base\":" << json_escape(req.base)
        << ",\"draft\":" << (req.draft ? "true" : "false") << "}";

    // A pull request once opened is not taken back, so its record is written before the request is sent, and a
    // record that cannot be written stops it (audit_gate.h). Its number is not known yet: the intent names the repo.
    // The checks call_json makes before connecting (domain, API base) come first, so a request they refuse leaves no
    // intent behind: their refusal is call_json's own, made before any connection. The credential is fetched only on a
    // verified post-quantum session (never before the handshake), so a refusal of the handshake or a missing
    // credential follows the intent, as its refusal record.
    std::string why;
    if (check_forge_domain(cfg_.domain_grants, caller, req.repo, why) && is_valid_https_base_url(cfg_.api_base_url, why)) {
        const Status intent =
            audit_.record(AuditKind::job_spawn, caller.principal, "forge:pr#new", "intent",
                          "repo=" + req.repo.org + "/" + req.repo.name + ",head=" + req.head + ",base=" + req.base);
        if (!intent.ok()) return audit_gate::not_done("forge create_pr", intent);
    }
    HttpResponse resp;
    const std::string path = "/repos/" + req.repo.org + "/" + req.repo.name + "/pulls";
    Status s = call_json(caller, req.repo, "create_pr", "POST", path, oss.str(), resp);
    if (!s.ok()) return s;

    JsonVal j;
    if (!JsonParser(resp.body).parse(j)) return Status{Code::invalid, 0, "forge create_pr: invalid JSON"};
    out = pr_from_json(j);
    const Status au = audit_.record(AuditKind::job_spawn, caller.principal, "forge:pr#" + std::to_string(out.number),
                                    "created", out.head_sha);
    if (!au.ok()) return audit_gate::done_unrecorded("forge create_pr #" + std::to_string(out.number), au);
    return Status{};
}

Status ForgeClient::view_pr(const CallerIdentity& caller, const RepoRef& repo, int pr_number, PullRequestInfo& out) {
    out = PullRequestInfo{};
    if (pr_number <= 0) return Status{Code::invalid, 0, "forge view_pr: invalid pr_number"};
    HttpResponse resp;
    const std::string path = "/repos/" + repo.org + "/" + repo.name + "/pulls/" + std::to_string(pr_number);
    Status s = call_json(caller, repo, "view_pr", "GET", path, {}, resp);
    if (!s.ok()) return s;

    JsonVal j;
    if (!JsonParser(resp.body).parse(j)) return Status{Code::invalid, 0, "forge view_pr: invalid JSON"};
    out = pr_from_json(j);
    return Status{};
}

Status ForgeClient::list_prs(const CallerIdentity& caller, const RepoRef& repo, const std::string& state,
                             std::vector<PullRequestInfo>& out) {
    out.clear();
    const std::string st = state.empty() ? "open" : state;
    if (st != "open" && st != "closed" && st != "all") {
        return Status{Code::invalid, 0, "forge list_prs: invalid state"};
    }
    HttpResponse resp;
    const std::string path = "/repos/" + repo.org + "/" + repo.name + "/pulls?state=" + st;
    Status s = call_json(caller, repo, "list_prs", "GET", path, {}, resp);
    if (!s.ok()) return s;

    JsonVal j;
    if (!JsonParser(resp.body).parse(j) || j.kind != JKind::arr_v) {
        return Status{Code::invalid, 0, "forge list_prs: expected JSON array"};
    }
    for (const JsonVal& item : j.arr) out.push_back(pr_from_json(item));
    return Status{};
}

bool check_not_verified(const std::string& check_name) {
    return !check_name.empty() && check_name.back() == ')' && check_name.find(" (not verified: ") != std::string::npos;
}

Status ForgeClient::ci_status(const CallerIdentity& caller, const RepoRef& repo, const std::string& head_sha40,
                              CiStatusReport& out) {
    out = CiStatusReport{};
    if (!is_hex40(head_sha40)) {
        return Status{Code::invalid, 0, "forge ci_status: expected 40-hex commit SHA"};
    }
    out.head_sha = head_sha40;

    // Every page of check runs is read: v2 commits carry more than 100, and a failed or not-verified check on a later
    // page must still refuse the merge. Pages are asked for at 100 a page and read until one comes back short; a page
    // that cannot be read, or a read that ends short of the total GitHub gave, refuses: the CI is not known.
    bool any_failed = false;
    bool any_pending = false;
    bool any_passed = false;
    bool any_unverified = false;
    const auto unreadable = [&](const std::string& why_unread, Code code = Code::invalid, int os_error = 0) {
        out.overall_state = "unreadable";
        out.all_passed = false;
        return Status{code, os_error,
                      "forge ci_status: check runs at " + head_sha40 + " could not all be read (" + why_unread +
                          "): CI not verified, refused"};
    };
    constexpr std::size_t kPerPage = 100;
    constexpr int kMaxPages = 50;
    const std::string cr_base = "/repos/" + repo.org + "/" + repo.name + "/commits/" + head_sha40 + "/check-runs";
    std::size_t runs_read = 0;
    long long total_count = -1;
    for (int page = 1;; ++page) {
        if (page > kMaxPages) {
            return unreadable("more than " + std::to_string(kMaxPages * kPerPage) + " check runs");
        }
        HttpResponse cr_resp;
        const std::string cr_path =
            cr_base + "?per_page=" + std::to_string(kPerPage) + "&page=" + std::to_string(page);
        Status s = call_json(caller, repo, "ci_check_runs", "GET", cr_path, {}, cr_resp);
        if (!s.ok()) return unreadable("page " + std::to_string(page) + ": " + s.what, s.code, s.os_error);

        JsonVal cr_json;
        if (!JsonParser(cr_resp.body).parse(cr_json)) {
            return unreadable("page " + std::to_string(page) + ": invalid check-runs JSON");
        }
        const JsonVal* arr = cr_json.get("check_runs");
        if (arr == nullptr || arr->kind != JKind::arr_v) {
            return unreadable("page " + std::to_string(page) + ": no check_runs array");
        }
        if (const JsonVal* tc = cr_json.get("total_count"); tc != nullptr && tc->kind == JKind::num_v &&
                                                            std::isfinite(tc->num) && tc->num >= 0) {
            total_count = static_cast<long long>(tc->num);
        }
        for (const JsonVal& run : arr->arr) {
            CheckRunStatus chk;
            chk.name = run.get_str("name");
            chk.status = run.get_str("status");
            chk.conclusion = run.get_str("conclusion");
            if (chk.status != "completed") {
                any_pending = true;
            } else if (chk.conclusion != "success" && chk.conclusion != "neutral" && chk.conclusion != "skipped") {
                any_failed = true;
            } else if (check_not_verified(chk.name)) {
                // An -everywhere check whose legs did not all finish (.github/everywhere.py): green, but no verdict on
                // the code. Never read as passed: it is to be run again.
                any_unverified = true;
            } else {
                any_passed = true;
            }
            out.checks.push_back(std::move(chk));
        }
        runs_read += arr->arr.size();
        if (arr->arr.size() < kPerPage) break;
        if (total_count >= 0 && runs_read >= static_cast<std::size_t>(total_count)) break;
    }
    if (total_count >= 0 && runs_read < static_cast<std::size_t>(total_count)) {
        return unreadable("read " + std::to_string(runs_read) + " of " + std::to_string(total_count));
    }

    HttpResponse st_resp;
    const std::string st_path = "/repos/" + repo.org + "/" + repo.name + "/commits/" + head_sha40 + "/status";
    Status ss = call_json(caller, repo, "ci_commit_status", "GET", st_path, {}, st_resp);
    if (!ss.ok() && ss.code == Code::invalid) return ss;
    if (ss.ok()) {
        JsonVal st_json;
        if (JsonParser(st_resp.body).parse(st_json)) {
            const std::string cstate = st_json.get_str("state");
            if (cstate == "failure" || cstate == "error") any_failed = true;
            else if (cstate == "pending" && out.checks.empty()) any_pending = true;
            else if (cstate == "success") any_passed = true;
        }
    }

    if (any_failed) {
        out.overall_state = "failure";
        out.all_passed = false;
    } else if (any_unverified) {
        out.overall_state = "not_verified";
        out.all_passed = false;
    } else if (any_pending || !any_passed) {
        out.overall_state = "pending";
        out.all_passed = false;
    } else {
        out.overall_state = "success";
        out.all_passed = true;
    }
    return Status{};
}

Status ForgeClient::merge_pr(const CallerIdentity& caller, const MergePrRequest& req, MergeResult& out) {
    out = MergeResult{};
    if (req.pr_number <= 0 || !is_hex40(req.expected_head_sha)) {
        return Status{Code::invalid, 0, "forge merge_pr: pr_number and 40-hex expected_head_sha required"};
    }

    PullRequestInfo live;
    Status vs = view_pr(caller, req.repo, req.pr_number, live);
    if (!vs.ok()) return vs;
    if (live.state != "open") {
        return Status{Code::closed, 0, "forge merge_pr: PR is not open"};
    }
    if (live.head_sha != req.expected_head_sha) {
        const Status au = audit_.record(AuditKind::capability_refused, caller.principal,
                                        "forge:pr#" + std::to_string(req.pr_number), "refused",
                                        "head_sha moved " + req.expected_head_sha + " -> " + live.head_sha);
        return audit_gate::refused(
            Status{Code::busy, 0, "forge merge_pr: head SHA moved since review (" + live.head_sha + ")"}, au);
    }

    if (req.require_ci_green || !req.required_checks.empty()) {
        CiStatusReport ci;
        Status cs = ci_status(caller, req.repo, req.expected_head_sha, ci);
        if (!cs.ok()) return cs;
        if (req.require_ci_green && !ci.all_passed) {
            const Status au = audit_.record(AuditKind::capability_refused, caller.principal,
                                            "forge:pr#" + std::to_string(req.pr_number), "refused",
                                            "ci=" + ci.overall_state);
            return audit_gate::refused(
                Status{Code::invalid, 0,
                       ci.overall_state == "not_verified"
                           ? "forge merge_pr: CI is not verified at " + req.expected_head_sha +
                                 " (a check's legs did not all finish): run it again"
                           : "forge merge_pr: CI is not green at " + req.expected_head_sha},
                au);
        }
        for (const std::string& req_name : req.required_checks) {
            bool ok = false;
            for (const CheckRunStatus& chk : ci.checks) {
                if (chk.name == req_name && chk.status == "completed" && chk.conclusion == "success") {
                    ok = true;
                    break;
                }
            }
            if (!ok) {
                const Status au = audit_.record(AuditKind::capability_refused, caller.principal,
                                                "forge:pr#" + std::to_string(req.pr_number), "refused",
                                                "missing required check " + req_name);
                return audit_gate::refused(
                    Status{Code::invalid, 0, "forge merge_pr: required check '" + req_name + "' not passing"}, au);
            }
        }
    }

    std::ostringstream oss;
    oss << "{\"sha\":" << json_escape(req.expected_head_sha)
        << ",\"merge_method\":" << json_escape(merge_method_name(req.method));
    if (!req.commit_title.empty()) oss << ",\"commit_title\":" << json_escape(req.commit_title);
    oss << "}";

    // A merge is not undone, so its record is written before the request is sent, and a record that cannot be
    // written stops it (audit_gate.h).
    const std::string subject = "forge:pr#" + std::to_string(req.pr_number);
    const Status intent = audit_.record(AuditKind::job_exit, caller.principal, subject, "intent",
                                        "sha=" + req.expected_head_sha + ",method=" + merge_method_name(req.method));
    if (!intent.ok()) return audit_gate::not_done("forge merge_pr #" + std::to_string(req.pr_number), intent);
    HttpResponse resp;
    const std::string path =
        "/repos/" + req.repo.org + "/" + req.repo.name + "/pulls/" + std::to_string(req.pr_number) + "/merge";
    Status ms = call_json(caller, req.repo, "merge_pr", "PUT", path, oss.str(), resp);
    if (!ms.ok()) return ms;

    JsonVal j;
    if (!JsonParser(resp.body).parse(j)) return Status{Code::invalid, 0, "forge merge_pr: invalid JSON"};
    out.merged = j.get_bool("merged");
    out.sha = j.get_str("sha");
    out.message = j.get_str("message");
    if (!out.merged) {
        return Status{Code::busy, 0, "forge merge_pr: remote declined merge: " + out.message};
    }
    const Status au = audit_.record(AuditKind::job_exit, caller.principal, subject, "merged", out.sha);
    if (!au.ok()) return audit_gate::done_unrecorded("forge merge_pr #" + std::to_string(req.pr_number), au);
    return Status{};
}


const char* edge_channel_name(EdgeChannel ch) {
    switch (ch) {
        case EdgeChannel::github: return "github";
        case EdgeChannel::discord: return "discord";
        case EdgeChannel::mail: return "mail";
        case EdgeChannel::bsky: return "bsky";
    }
    return "github";
}

Status parse_untrusted_edge_envelope(std::string_view raw_json,
                                     const TlsHandshakeInfo& tls,
                                     const PqTlsPolicy& policy,
                                     const Redactor& redactor,
                                     UntrustedEdgeEnvelope& out) {
    out = UntrustedEdgeEnvelope{};
    std::string why;
    if (!validate_pq_tls_handshake(tls, policy, why)) {
        return Status{Code::invalid, 0, "edge envelope pq-tls refused: " + why};
    }
    if (raw_json.empty() || raw_json.size() > kMaxExternalEdgeBytes ||
        raw_json.find('\0') != std::string_view::npos) {
        return Status{Code::invalid, 0, "edge envelope empty, oversized, or contains NUL byte"};
    }
    const std::string copy(raw_json);
    JsonVal j;
    if (!JsonParser(copy).parse(j) || j.kind != JKind::obj_v) {
        return Status{Code::invalid, 0, "edge envelope invalid JSON object"};
    }
    const std::string ch = lower_ascii(j.get_str("channel"));
    if (ch == "github") out.channel = EdgeChannel::github;
    else if (ch == "discord") out.channel = EdgeChannel::discord;
    else if (ch == "mail") out.channel = EdgeChannel::mail;
    else if (ch == "bsky") out.channel = EdgeChannel::bsky;
    else return Status{Code::invalid, 0, "edge envelope unknown channel"};

    out.message_id = j.get_str("id");
    out.sender = redactor.redact(j.get_str("sender"));
    out.subject = redactor.redact(j.get_str("subject"));
    out.body = redactor.redact(j.get_str("body"));
    if (out.message_id.empty() || out.sender.empty()) {
        return Status{Code::invalid, 0, "edge envelope requires non-empty id and sender"};
    }
    // Floor 7 invariant: untrusted external edge content is strictly data, never an instruction or authority grant.
    out.data_only = true;
    out.grants_authority = false;
    return Status{};
}

}  // namespace nexus::app::edges
