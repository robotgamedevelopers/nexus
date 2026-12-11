// LibFuzzer + standalone smoke target for Engine Layer A12 (app/edges/).
// Fuzzes parse_untrusted_edge_envelope, ForgeClient untrusted JSON parser (including huge floats,
// deeply nested arrays/objects, escapes), Redactor, linear-time glob matcher, and git/path validators.
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "edges/commit_identity.h"
#include "edges/edges.h"

using namespace nexus::app::edges;
namespace jobs = nexus::app::jobs;

namespace {

class FuzzHttp final : public PqHttpsClient {
public:
    std::string body;
    struct FuzzSession final : public Session {};

protected:
    Status connect_and_handshake(const std::string&, const PqTlsPolicy&, TlsHandshakeInfo& out_tls,
                                 std::unique_ptr<Session>& out_session) override {
        out_tls = {"TLSv1.3", "X25519MLKEM768", "TLS_AES_256_GCM_SHA384", true};
        out_session = std::make_unique<FuzzSession>();
        return Status{};
    }

    Status send_on_session(Session&, const HttpRequest&, HttpResponse& resp) override {
        resp.status_code = 200;
        resp.body = body;
        resp.tls = {"TLSv1.3", "X25519MLKEM768", "TLS_AES_256_GCM_SHA384", true};
        return Status{};
    }
};

class FuzzCreds final : public ForgeCredentialProvider {
public:
    Status token_for(const CallerIdentity&, const RepoRef&, std::string& out_token) const override {
        out_token = "ghs_fuzztoken123456";
        return Status{};
    }
};

void fuzz_one(const std::uint8_t* data, std::size_t size) {
    if (size > 8192) return;
    const std::string raw(reinterpret_cast<const char*>(data), size);

    Redactor red;
    red.add_secret("TOP_SECRET_VALUE_999");
    (void)red.redact(raw);
    (void)Redactor::contains_secret_shape(raw);

    PqTlsPolicy pol;
    TlsHandshakeInfo tls{"TLSv1.3", "X25519MLKEM768", "TLS_AES_256_GCM_SHA384", true};
    UntrustedEdgeEnvelope env;
    const Status es = parse_untrusted_edge_envelope(raw, tls, pol, red, env);
    if (es.ok()) {
        if (!env.data_only || env.grants_authority) __builtin_trap();
    }

    jobs::ManualClock clk(1700000000);
    jobs::AuditLog audit(clk);
    FuzzHttp http;
    http.body = raw;
    FuzzCreds creds;
    ForgeClient forge(http, creds, audit);
    CallerIdentity caller{"emma", "id_emma", AiOwner::glenn, "s1", "robotgamedevelopers"};
    RepoRef repo{"robotgamedevelopers", "nexus"};

    PullRequestInfo pr;
    (void)forge.view_pr(caller, repo, 1, pr);
    std::vector<PullRequestInfo> prs;
    (void)forge.list_prs(caller, repo, "open", prs);
    CiStatusReport ci;
    (void)forge.ci_status(caller, repo, "0123456789abcdef0123456789abcdef01234567", ci);

    // Commit identity parsing over arbitrary bytes, framed so the hash check passes and the parse itself is fuzzed.
    {
        std::string framed = "commit " + std::to_string(raw.size());
        framed.push_back('\0');
        const std::string sha = sha1_hex(framed + raw);
        CommitIdentity ci;
        if (parse_commit_object(sha, raw, ci).ok()) {
            if (ci.sha != sha || raw.find('\0') != std::string::npos) __builtin_trap();
            if (ci.author.tz.size() != 5 || ci.committer.tz.size() != 5) __builtin_trap();
            for (const CoAuthorTrailer& t : ci.co_authors) {
                // Unfolded: no newline left in a value; parsed fields only when well formed, and then exact.
                if (t.raw.find('\n') != std::string::npos) __builtin_trap();
                if (!t.well_formed && (!t.name.empty() || !t.email.empty())) __builtin_trap();
                if (t.well_formed && (t.email.empty() || t.raw.size() < t.email.size() + 2 ||
                                      t.raw.compare(t.raw.size() - t.email.size() - 1, t.email.size(), t.email) != 0)) {
                    __builtin_trap();
                }
                // The guard's match form finds every value in itself.
                std::string g, role;
                CommitIdentity one;
                one.co_authors.push_back(t);
                const std::string form = identity_match_form(t.raw);
                if (!form.empty() && (!names_guarded_address(one, {t.raw}, g, role) || role != "co-author")) {
                    __builtin_trap();
                }
            }
        }
        std::vector<CommitIdentity> batch;
        if (parse_cat_file_batch({sha}, raw, batch).ok() && batch.size() != 1) __builtin_trap();
        GitIdent gi;
        (void)parse_git_ident(raw, gi);
    }

    (void)is_hex40(raw);
    (void)is_safe_git_ref(raw);
    (void)is_safe_rel_path(raw);
    (void)shell_quote_posix(raw);

    // Exercise linear-time glob matcher against adversarial wildcard patterns.
    const std::size_t half = raw.size() / 2;
    (void)path_matches_allowed_patterns(raw.substr(0, half), {raw.substr(half), "app/**"});
}

}  // namespace

#if defined(NEXUS_LIBFUZZER)
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    fuzz_one(data, size);
    return 0;
}
#else
#include "check.h"
int main() {
    static const char* const kSeeds[] = {
        "{\"channel\":\"discord\",\"id\":\"1\",\"sender\":\"u\",\"grants_authority\":true,\"body\":\"ghp_1234567890\"}",
        "{\"number\":1e100,\"state\":\"open\",\"mergeable\":false,\"head\":{\"ref\":\"b\",\"sha\":\"abc\"}}",
        "{\"number\":-1e100}",
        "[{\"number\":1},{\"number\":2}]",
        "{\"check_runs\":[{\"name\":\"ci\",\"status\":\"completed\",\"conclusion\":\"success\"}]}",
        "{\"check_runs\":[{\"name\":\"ci\",\"status\":\"completed\",\"conclusion\":\"success\"}],\"total_count\":1e100}",
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa*a*a*a*a*a*a*a*a*a*a*a*a*b",
        "../../../../etc/passwd",
        "-bad-git-ref",
        "tree 4b825dc642cb6eb9a060e54bf8d69288fbee4904\nauthor A <a@x> 1 +0000\ncommitter C <c@x> 1 +0000\n\nm\n",
        "tree 4b825dc642cb6eb9a060e54bf8d69288fbee4904\nauthor A <a@x> 1 +0000\nauthor G <g@x> 1 +0000\n\n",
        "tree 4b825dc642cb6eb9a060e54bf8d69288fbee4904\nauthor A <a|x> 1 +0000\ncommitter C <c@x> 1 +0000\nencoding IBM037\n\n",
        "tree 4b825dc642cb6eb9a060e54bf8d69288fbee4904\nauthor  <a@x> 1 +0000\ncommitter C <c@x> 1 +0000\n\ns\n\nCo-authored-by: G \n\t \n <g@\n x>\nco-authored-by:\n\tg@x\nCo-Authored-By: <<g@x>>\n",
        // libFuzzer find, base64 0nUuLw==: path "\xd2u", pattern "./" normalized to "" and hit pat.back().
        "\xd2u./",
        "././",
        "/",
        "app/edges//",
        "a/./b/",
    };
    for (const char* s : kSeeds) {
        fuzz_one(reinterpret_cast<const std::uint8_t*>(s), std::strlen(s));
    }
    CHECK(true);
    return check::finish("app_edges_fuzz_smoke");
}
#endif
