// Unit tests of the outbound HTTPS client (app/outbound/outbound.h) against the in-process fake (fake_tls.h): no
// sockets, no real time (the clock is a variable the tests move), no network. Each test names what it would catch.
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "app/broker/policy.h"
#include "app/engine/async_jobs.h"
#include "app/outbound/outbound.h"
#include "check.h"
#include "fake_tls.h"
#include "nexus/vault/format.h"
#include "nexus/vault/vault.h"
#include "nexus/vault/wrap.h"

namespace ob = nexus::app::outbound;
namespace engine = nexus::app::engine;

namespace {

// A credential that is never on the heap of the test itself.
constexpr char kToken[] = "fake-outbound-credential-0123456789-abcdefghijklmnop";

struct Rig {
    fake::Backend backend;
    fake::Secrets secrets;
    std::uint64_t now = 1000;
    std::atomic<bool> cancel{false};
    std::shared_ptr<ob::HttpsClient> shared =
        std::make_shared<ob::HttpsClient>(backend, &secrets, [this] { return now; });
    ob::HttpsClient& client = *shared;
    Rig() { secrets.value = kToken; }
};

ob::HttpsCall get(const std::string& url = "https://discord.com/api/v10/users/@me") {
    ob::HttpsCall c;
    c.url = url;
    return c;
}

ob::Credential bot_token() {
    ob::Credential c;
    c.seat = "emma";
    c.name = "DISCORD_TOKEN";
    c.prefix = "Bot ";
    return c;
}

bool has(const std::string& hay, const std::string& needle) { return hay.find(needle) != std::string::npos; }

// A plain GET: the request on the wire is HTTP/1.1 with the client's own Host, Connection: close and no body; the
// answer is parsed. Catches a malformed request line or a dropped header.
void test_plain_get() {
    Rig r;
    r.backend.script.response = fake::ok_response("{\"id\":\"1\"}");
    const ob::HttpsAnswer a = r.client.call(get(), r.cancel);
    CHECK_MSG(a.outcome == ob::Outcome::ok, a.error);
    CHECK(a.status == 200);
    CHECK(a.body == "{\"id\":\"1\"}");
    CHECK(a.tls.kex == "X25519MLKEM768");
    const std::string& w = r.backend.sent.str();
    CHECK(w.rfind("GET /api/v10/users/@me HTTP/1.1\r\nHost: discord.com\r\n", 0) == 0);
    CHECK(has(w, "\r\nConnection: close\r\n"));
    CHECK(has(w, "\r\nAccept-Encoding: identity\r\n"));
    CHECK(!has(w, "Content-Length"));
    CHECK(w.size() >= 4 && w.substr(w.size() - 4) == "\r\n\r\n");
    CHECK(r.secrets.leases == 0);
    // The dial offers only hybrid post-quantum groups and 256-bit suites, with the call's deadline.
    CHECK(r.backend.last_dial.groups == ob::offered_groups());
    CHECK(r.backend.last_dial.ciphers == ob::offered_ciphers());
    CHECK(r.backend.last_dial.deadline_ms == 1000 + ob::kDefaultTimeoutMs);
    CHECK(r.backend.last_dial.host == "discord.com" && r.backend.last_dial.port == 443);
    bool classical_offered = false;
    for (const auto& g : r.backend.last_dial.groups) classical_offered = classical_offered || g == "X25519";
    CHECK(!classical_offered);
}

// A port and a query: Host carries the port; a bare query gets a / path. Catches a Host header without its port.
void test_port_and_query() {
    Rig r;
    r.backend.script.response = fake::ok_response("{}");
    const ob::HttpsAnswer a = r.client.call(get("https://pds.example:8443?x=1"), r.cancel);
    CHECK_MSG(a.outcome == ob::Outcome::ok, a.error);
    CHECK(r.backend.sent.str().rfind("GET /?x=1 HTTP/1.1\r\nHost: pds.example:8443\r\n", 0) == 0);
    CHECK(r.backend.last_dial.port == 8443);
}

// The credential goes into its header from the vault at the moment of use, after the handshake checked out.
// Catches a credential leased before the post-quantum check, or sent in the wrong place.
void test_credential_header() {
    Rig r;
    int lease_at_connects = -1;
    r.backend.script.response = fake::ok_response("{}");
    ob::HttpsCall c = get();
    c.credential = bot_token();
    r.backend.script.on_op = [&](const char* op) {
        if (std::string(op) == "write") lease_at_connects = r.secrets.leases;
    };
    const ob::HttpsAnswer a = r.client.call(c, r.cancel);
    CHECK_MSG(a.outcome == ob::Outcome::ok, a.error);
    CHECK(r.secrets.leases == 1);
    CHECK(lease_at_connects == 1);
    CHECK(has(r.backend.sent.str(), std::string("\r\nAuthorization: Bot ") + kToken + "\r\n"));
}

// A classical-only server: refused by name, before a byte is sent and before the credential is leased.
// Catches the client accepting X25519 alone, or leasing the secret before the check.
void test_classical_server_refused() {
    for (const char* group : {"X25519", "secp256r1", "", "x25519kyber768draft00"}) {
        Rig r;
        r.backend.script.tls.kex = group;
        r.backend.script.response = fake::ok_response("{}");
        ob::HttpsCall c = get();
        c.credential = bot_token();
        const ob::HttpsAnswer a = r.client.call(c, r.cancel);
        CHECK(a.outcome == ob::Outcome::refused);
        CHECK_MSG(has(a.error, "PQ-TLS refused") && has(a.error, std::string("'") + group + "'"), a.error);
        CHECK(has(a.error, "discord.com"));
        CHECK(r.backend.sent.str().empty());
        CHECK(r.secrets.leases == 0);
    }
}

// A certificate verified for another name, and a group the client never offered (pure ML-KEM): refused before
// sending. Catches a backend's report taken on trust.
void test_name_and_offered_group() {
    Rig name;
    name.backend.script.tls.verified_name = "evil.example";
    name.backend.script.response = fake::ok_response("{}");
    const ob::HttpsAnswer a = name.client.call(get(), name.cancel);
    CHECK(a.outcome == ob::Outcome::refused && a.error.find("'evil.example', not 'discord.com'") != std::string::npos);
    CHECK(name.backend.sent.str().empty());
    Rig pure;
    pure.backend.script.tls.kex = "MLKEM1024";
    pure.backend.script.response = fake::ok_response("{}");
    const ob::HttpsAnswer b = pure.client.call(get(), pure.cancel);
    CHECK_MSG(b.outcome == ob::Outcome::refused && b.error.find("was not offered") != std::string::npos, b.error);
    CHECK(pure.backend.sent.str().empty());
}

// An unverified chain, TLS 1.2, a 128-bit suite: each refused before sending. Catches a missing check.
void test_other_handshake_refusals() {
    struct Case {
        const char* version;
        const char* cipher;
        bool verified;
        const char* words;
    };
    for (const Case& k : {Case{"TLSv1.3", "TLS_AES_256_GCM_SHA384", false, "certificate verification"},
                          Case{"TLSv1.2", "TLS_AES_256_GCM_SHA384", true, "requires TLSv1.3"},
                          Case{"TLSv1.3", "TLS_AES_128_GCM_SHA256", true, "256-bit AEAD"}}) {
        Rig r;
        r.backend.script.tls.tls_version = k.version;
        r.backend.script.tls.cipher = k.cipher;
        r.backend.script.tls.peer_verified = k.verified;
        r.backend.script.response = fake::ok_response("{}");
        const ob::HttpsAnswer a = r.client.call(get(), r.cancel);
        CHECK(a.outcome == ob::Outcome::refused);
        CHECK_MSG(has(a.error, k.words), a.error);
        CHECK(r.backend.sent.str().empty());
    }
}

// Requests the client refuses before dialling. Catches http://, header injection, and a caller taking over framing.
void test_request_refusals() {
    auto refused = [](ob::HttpsCall c, const char* words) {
        Rig r;
        r.backend.script.response = fake::ok_response("{}");
        const ob::HttpsAnswer a = r.client.call(c, r.cancel);
        CHECK(a.outcome == ob::Outcome::refused);
        CHECK_MSG(has(a.error, words), a.error);
        CHECK(r.backend.connects == 0);
    };
    refused(get("http://discord.com/api"), "https://");
    refused(get("https://user@discord.com/api"), "user information");
    refused(get("https:///api"), "no host");
    refused(get("https://discord.com/a b"), "space or control");
    refused(get("https://discord.com:0/"), "port");
    refused(get("https://discord.com:99999/"), "port");
    ob::HttpsCall inj = get();
    inj.headers.emplace_back("X-Note", "a\r\nAuthorization: x");
    refused(inj, "invalid header");
    ob::HttpsCall host = get();
    host.headers.emplace_back("Host", "elsewhere.example");
    refused(host, "client's own");
    ob::HttpsCall te = get();
    te.headers.emplace_back("Transfer-Encoding", "chunked");
    refused(te, "client's own");
    ob::HttpsCall method = get();
    method.method = "GET /x";
    refused(method, "method");
    ob::HttpsCall zero = get();
    zero.timeout_ms = 0;
    refused(zero, "timeout");
    ob::HttpsCall marker = get();
    marker.method = "POST";
    marker.body = "{\"password\":\"@@\"}";
    marker.credential = bot_token();
    marker.credential->into = ob::Credential::Into::json_body;
    marker.credential->body_marker = "@@SECRET@@";
    refused(marker, "exactly once");
}

// A credential put into a JSON body: JSON-escaped, Content-Length counted after. Catches a broken body or length.
void test_credential_json_body() {
    static constexpr char kQuoted[] = "pa\"ss\\word\nwith-enough-length";
    Rig r;
    r.secrets.name = "BSKY_APP_PASSWORD";
    r.secrets.value = kQuoted;
    r.backend.script.response = fake::ok_response("{\"accessJwt\":\"x\"}");
    ob::HttpsCall c = get("https://bsky.social/xrpc/com.atproto.server.createSession");
    c.method = "POST";
    c.headers.emplace_back("Content-Type", "application/json");
    c.body = "{\"identifier\":\"emma.example\",\"password\":\"@@SECRET@@\"}";
    ob::Credential cred;
    cred.seat = "emma";
    cred.name = "BSKY_APP_PASSWORD";
    cred.into = ob::Credential::Into::json_body;
    cred.body_marker = "@@SECRET@@";
    c.credential = cred;
    const ob::HttpsAnswer a = r.client.call(c, r.cancel);
    CHECK_MSG(a.outcome == ob::Outcome::ok, a.error);
    const std::string body = "{\"identifier\":\"emma.example\",\"password\":\"pa\\\"ss\\\\word\\nwith-enough-length\"}";
    const std::string& w = r.backend.sent.str();
    CHECK(has(w, "\r\nContent-Length: " + std::to_string(body.size()) + "\r\n"));
    CHECK(w.size() >= body.size() && w.substr(w.size() - body.size()) == body);
    CHECK(!has(w, "Authorization"));
}

// A credential that cannot go in a header, and a lease that fails: nothing is sent and the error names the credential
// and never holds its value. Catches header injection through the secret, and a leaked secret in an error.
void test_credential_failures() {
    static constexpr char kBad[] = "token-with\r\nX-Evil: 1-and-length";
    {
        Rig r;
        r.secrets.value = kBad;
        r.backend.script.response = fake::ok_response("{}");
        ob::HttpsCall c = get();
        c.credential = bot_token();
        const ob::HttpsAnswer a = r.client.call(c, r.cancel);
        CHECK(a.outcome == ob::Outcome::failed);
        CHECK_MSG(has(a.error, "DISCORD_TOKEN") && !has(a.error, "X-Evil"), a.error);
        CHECK(r.backend.sent.str().empty());
    }
    {
        Rig r;
        r.secrets.fail_why = "secret 'DISCORD_TOKEN' not found in seat 'emma'";
        r.backend.script.response = fake::ok_response("{}");
        ob::HttpsCall c = get();
        c.credential = bot_token();
        const ob::HttpsAnswer a = r.client.call(c, r.cancel);
        CHECK(a.outcome == ob::Outcome::failed);
        CHECK_MSG(has(a.error, "credential 'DISCORD_TOKEN' unavailable"), a.error);
        CHECK(r.backend.sent.str().empty());
    }
    {
        Rig r;  // no secret source at all
        ob::HttpsClient bare(r.backend, nullptr, [] { return std::uint64_t{0}; });
        ob::HttpsCall c = get();
        c.credential = bot_token();
        const ob::HttpsAnswer a = bare.call(c, r.cancel);
        CHECK(a.outcome == ob::Outcome::refused);
        CHECK(r.backend.connects == 0);
    }
}

// The credential is scrubbed from every error and from the answer: a backend whose error quotes it, a server that
// echoes it (raw and base64). Catches an unredacted error or body.
void test_redaction() {
    {
        Rig r;
        r.backend.script.read_io = ob::Io::failed;
        r.backend.script.read_error = std::string("alert from peer about ") + kToken;
        ob::HttpsCall c = get();
        c.credential = bot_token();
        const ob::HttpsAnswer a = r.client.call(c, r.cancel);
        CHECK(a.outcome == ob::Outcome::failed);
        CHECK_MSG(!has(a.error, kToken) && has(a.error, "<DISCORD_TOKEN>"), a.error);
    }
    {
        Rig r;
        // base64 of kToken, as a Basic or SASL echo would carry it.
        const std::string b64 = "ZmFrZS1vdXRib3VuZC1jcmVkZW50aWFsLTAxMjM0NTY3ODktYWJjZGVmZ2hpamtsbW5vcA==";
        r.backend.script.response =
            fake::ok_response(std::string("{\"echo\":\"") + kToken + "\",\"b64\":\"" + b64 + "\"}");
        ob::HttpsCall c = get();
        c.credential = bot_token();
        const ob::HttpsAnswer a = r.client.call(c, r.cancel);
        CHECK_MSG(a.outcome == ob::Outcome::ok, a.error);
        CHECK_MSG(!has(a.body, kToken) && !has(a.body, b64), a.body);
        CHECK(has(a.body, "\"echo\":\"<DISCORD_TOKEN>\""));
    }
}

// The deadline: the clock passes it while the client waits on a read: timed_out, nothing more read after it.
// Catches a client that ignores its deadline.
void test_deadline() {
    Rig r;
    r.backend.script.response = fake::ok_response("{\"slow\":true}");
    r.backend.script.read_sizes = {5};
    int reads = 0;
    r.backend.script.on_op = [&](const char* op) {
        if (std::string(op) == "read" && ++reads == 3) r.now += ob::kDefaultTimeoutMs;
    };
    ob::HttpsCall c = get();
    c.credential = bot_token();
    const ob::HttpsAnswer a = r.client.call(c, r.cancel);
    CHECK(a.outcome == ob::Outcome::timed_out);
    CHECK_MSG(has(a.error, "timed out after 25000 ms"), a.error);
    CHECK(r.backend.reads == 3);
    CHECK(a.body.empty());

    // A server that never answers: the backend gives up at the deadline and so does the call.
    Rig quiet;
    quiet.backend.script.close_at_end = false;
    quiet.backend.script.on_op = [&](const char* op) {
        if (std::string(op) == "read") quiet.now += ob::kDefaultTimeoutMs;
    };
    const ob::HttpsAnswer q = quiet.client.call(get(), quiet.cancel);
    CHECK(q.outcome == ob::Outcome::timed_out);

    // Already past the deadline once connected: no request is sent.
    Rig late;
    late.backend.script.on_op = [&](const char* op) {
        if (std::string(op) == "connect") late.now += ob::kDefaultTimeoutMs;
    };
    const ob::HttpsAnswer l = late.client.call(get(), late.cancel);
    CHECK(l.outcome == ob::Outcome::timed_out);
    CHECK(late.backend.sent.str().empty());
}

// Cancel: the job's cancel flag stops the call at its next step. Catches a client that runs on after a cancel.
void test_cancel() {
    Rig r;
    r.backend.script.response = fake::ok_response("{}");
    r.backend.script.write_max = 8;
    int writes = 0;
    r.backend.script.on_op = [&](const char* op) {
        if (std::string(op) == "write" && ++writes == 2) r.cancel.store(true);
    };
    const ob::HttpsAnswer a = r.client.call(get(), r.cancel);
    CHECK(a.outcome == ob::Outcome::cancelled);
    CHECK(writes == 2);
    CHECK(r.backend.reads == 0);
}

// The bound on the answer, for each framing: at the bound it is ok, one byte over is too_large, and a declared length
// over the bound is refused without reading the rest. Catches an unbounded read.
void test_bound() {
    auto run = [](const std::string& response, std::size_t bound, std::vector<std::size_t> sizes = {}) {
        Rig r;
        r.backend.script.response = response;
        r.backend.script.read_sizes = std::move(sizes);
        ob::HttpsCall c = get();
        c.max_response_bytes = bound;
        ob::HttpsAnswer a = r.client.call(c, r.cancel);
        return std::make_pair(std::move(a), r.backend.reads);
    };
    const std::string ten = "0123456789";
    CHECK(run(fake::ok_response(ten), 10).first.outcome == ob::Outcome::ok);
    const auto over = run(fake::ok_response(ten), 9);
    CHECK(over.first.outcome == ob::Outcome::too_large);
    CHECK_MSG(has(over.first.error, "larger than 9 bytes"), over.first.error);
    CHECK(over.first.body.empty());
    // Declared over the bound: refused on the head, the body is not read.
    const auto big = run(fake::ok_response(std::string(100000, 'x')), 10, {64});
    CHECK(big.first.outcome == ob::Outcome::too_large);
    CHECK(big.second <= 2);
    // Chunked.
    const std::string chunked_head = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n";
    const std::string chunks = "4;ext=1\r\n0123\r\n6\r\n456789\r\n0\r\nX-Trailer: t\r\n\r\n";
    const auto ch_ok = run(chunked_head + chunks, 10, {3});
    CHECK_MSG(ch_ok.first.outcome == ob::Outcome::ok, ch_ok.first.error);
    CHECK(ch_ok.first.body == ten);
    CHECK(run(chunked_head + chunks, 9, {3}).first.outcome == ob::Outcome::too_large);
    // Until close.
    const std::string close_head = "HTTP/1.1 200 OK\r\nConnection: close\r\n\r\n";
    CHECK(run(close_head + ten, 10, {4}).first.outcome == ob::Outcome::ok);
    CHECK(run(close_head + ten, 9, {4}).first.outcome == ob::Outcome::too_large);
    // A head over kMaxHeadBytes.
    const auto head = run("HTTP/1.1 200 OK\r\nX-Big: " + std::string(ob::kMaxHeadBytes, 'h') + "\r\n\r\n", 10);
    CHECK(head.first.outcome == ob::Outcome::failed);
    CHECK_MSG(has(head.first.error, "head larger than"), head.first.error);
}

// Response framing errors and interim answers. Catches a truncated body read as whole, and smuggling-shaped heads.
void test_framing() {
    auto run = [](const std::string& response) {
        Rig r;
        r.backend.script.response = response;
        r.backend.script.read_sizes = {7};
        return r.client.call(get(), r.cancel);
    };
    const ob::HttpsAnswer trunc = run("HTTP/1.1 200 OK\r\nContent-Length: 20\r\n\r\nshort");
    CHECK(trunc.outcome == ob::Outcome::failed);
    CHECK_MSG(has(trunc.error, "truncated"), trunc.error);
    CHECK(run("HTTP/1.1 200 OK\r\nContent-Length: 3\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n").outcome ==
          ob::Outcome::failed);
    CHECK(run("HTTP/1.1 200 OK\r\nContent-Length: 3\r\nContent-Length: 4\r\n\r\nabcd").outcome == ob::Outcome::failed);
    CHECK(run("HTTP/1.1 200 OK\r\nTransfer-Encoding: gzip\r\n\r\nxx").outcome == ob::Outcome::failed);
    CHECK(run("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nzz\r\n").outcome == ob::Outcome::failed);
    CHECK(run("SMTP 220 hello\r\n\r\n").outcome == ob::Outcome::failed);
    CHECK(run("HTTP/1.1 200 OK\r\nno colon here\r\n\r\n").outcome == ob::Outcome::failed);
    CHECK(run("HTTP/1.1 200 OK\r\nContent-Le").outcome == ob::Outcome::failed);
    const ob::HttpsAnswer interim = run("HTTP/1.1 100 Continue\r\n\r\n" + fake::ok_response("{}", "201 Created"));
    CHECK_MSG(interim.outcome == ob::Outcome::ok, interim.error);
    CHECK(interim.status == 201 && interim.body == "{}");
    const ob::HttpsAnswer empty = run("HTTP/1.1 204 No Content\r\n\r\n");
    CHECK(empty.outcome == ob::Outcome::ok && empty.status == 204 && empty.body.empty());
    // An error status is an answer, with its body: the tool reads it.
    const ob::HttpsAnswer denied = run(fake::ok_response("{\"message\":\"Missing Access\"}", "403 Forbidden"));
    CHECK(denied.outcome == ob::Outcome::ok && denied.status == 403 && has(denied.body, "Missing Access"));
    // Header names come back lowercased.
    bool saw = false;
    for (const auto& h : denied.headers) saw = saw || (h.first == "content-type" && h.second == "application/json");
    CHECK(saw);
}

// Connect failures and write failures are failures, with the backend's words. Catches a swallowed error.
void test_io_failures() {
    Rig r;
    r.backend.script.connect_ok = false;
    const ob::HttpsAnswer a = r.client.call(get(), r.cancel);
    CHECK(a.outcome == ob::Outcome::failed);
    CHECK_MSG(has(a.error, "connection refused") && has(a.error, "discord.com"), a.error);
    Rig w;
    w.backend.script.write_io = ob::Io::failed;
    const ob::HttpsAnswer b = w.client.call(get(), w.cancel);
    CHECK(b.outcome == ob::Outcome::failed);
    CHECK_MSG(has(b.error, "sending failed"), b.error);
}

// The broker's transport over the client: what social_services.cpp calls. Catches a lost status, body, or refusal.
void test_transport_adapter() {
    Rig r;
    r.backend.script.response = fake::ok_response("{\"ok\":1}");
    ob::OutboundTlsTransport t(r.client, r.cancel);
    nexus::app::broker::HttpRequest req;
    req.method = "GET";
    req.url = "https://discord.com/api/v10/gateway";
    req.on_handshake_verify = [](const nexus::app::broker::PqTlsSessionInfo& s, std::string& why) {
        return nexus::app::broker::verify_pq_tls(s, why);
    };
    const nexus::app::broker::HttpResponse resp = t.http_request(req);
    CHECK_MSG(resp.error.empty(), resp.error);
    CHECK(resp.status_code == 200 && resp.body == "{\"ok\":1}" && resp.tls.kex == "X25519MLKEM768");

    nexus::app::broker::PqTlsSessionInfo info;
    std::string why;
    CHECK(t.check_pq_tls("discord.com", 443, info, why));
    CHECK(info.kex == "X25519MLKEM768");

    Rig c;
    c.backend.script.tls.kex = "X25519";
    ob::OutboundTlsTransport classical(c.client, c.cancel);
    CHECK(!classical.check_pq_tls("discord.com", 443, info, why));
    CHECK_MSG(why.rfind("PQ-TLS refused", 0) == 0, why);
    const nexus::app::broker::HttpResponse refused = classical.http_request(req);
    CHECK_MSG(refused.error.rfind("PQ-TLS refused", 0) == 0, refused.error);

    std::vector<std::string> lines;
    CHECK(!t.mail_session("IMAP", "mail.example", 993, {"A001 NOOP"}, info, lines, why));
    CHECK_MSG(has(why, "part 2"), why);
}

// The call runs as an async job: nothing happens on submit (the loop's thread), the worker makes the call, the loop
// delivers the answer once. A deadline that passes first answers timed_out, once. Catches a call made on the loop,
// a lost answer, or two answers.
void test_async_job() {
    Rig r;
    r.backend.script.response = fake::ok_response("{\"queued\":true}");
    engine::AsyncJobCoordinator coord(/*manual_executor=*/true);
    const auto conn = coord.open_connection(7);
    std::vector<ob::HttpsAnswer> answers;
    ob::JobOwner owner;
    owner.ai_name = "emma";
    owner.session_id = "s1";
    owner.conn = conn;
    owner.tool_name = "nexus_discord";
    std::uint64_t job = 0;
    CHECK(coord.submit(ob::make_https_job(r.shared, get(), owner, 5000,
                                          [&](ob::HttpsAnswer a) { answers.push_back(std::move(a)); }),
                       &job)
              .ok());
    CHECK(r.backend.connects == 0);  // submitting made no call
    const auto snap = coord.snapshot_job(job);
    CHECK(snap && snap->deadline_ms == 5000 + ob::kDefaultTimeoutMs && snap->tool_name == "nexus_discord");
    CHECK(coord.run_next_manual_work());
    CHECK(r.backend.connects == 1);
    CHECK(answers.empty());  // the worker does not answer; the loop does
    CHECK(coord.drain_completions() == 1);
    CHECK(answers.size() == 1 && answers[0].outcome == ob::Outcome::ok && answers[0].body == "{\"queued\":true}");

    // The deadline passes before the worker runs: one timed_out answer; the late worker sees the cancel and adds none.
    Rig s;
    s.backend.script.response = fake::ok_response("{}");
    std::vector<ob::HttpsAnswer> late;
    std::uint64_t job2 = 0;
    CHECK(coord.submit(ob::make_https_job(s.shared, get(), owner, 6000,
                                          [&](ob::HttpsAnswer a) { late.push_back(std::move(a)); }),
                       &job2)
              .ok());
    CHECK(coord.check_deadlines(6000 + ob::kDefaultTimeoutMs) == 1);
    CHECK(coord.drain_completions() == 1);
    CHECK(late.size() == 1 && late[0].outcome == ob::Outcome::timed_out);
    coord.run_next_manual_work();
    coord.drain_completions();
    CHECK(late.size() == 1);
    CHECK(s.backend.sent.str().empty());

    // One that waits its whole deadline for a descriptor slot is told that it never started, not that it may have run.
    coord.set_descriptor_slots(1);
    std::vector<ob::HttpsAnswer> waited;
    for (int i = 0; i < 2; ++i) {
        CHECK(coord.submit(ob::make_https_job(r.shared, get(), owner, 200,
                                              [&](ob::HttpsAnswer a) { waited.push_back(std::move(a)); }),
                           nullptr)
                  .ok());
    }
    const int before = r.backend.connects;
    CHECK(coord.check_deadlines(200 + ob::kDefaultTimeoutMs) == 2);
    CHECK(coord.drain_completions() == 2);
    CHECK(waited.size() == 2 && waited[0].outcome == ob::Outcome::timed_out && !has(waited[0].error, "never started"));
    CHECK(waited.size() == 2 && waited[1].outcome == ob::Outcome::timed_out &&
          has(waited[1].error, "never started: nothing was sent"));
    CHECK(r.backend.connects == before);
    coord.shutdown();
}

// Secrets from the vault: the seat's own secret by name, and a missing one refused with words that hold no secret.
// Catches a lease from the wrong seat or a secret in an error. (The vault lives in this test's working directory.)
void test_vault_source() {
    namespace v = nexus::app::vault;
    const std::filesystem::path root = std::filesystem::current_path() / "vault-source";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    v::VaultStore store(root.string());
    CHECK(store.load().ok());
    v::PqIdentity emma, ada;
    CHECK(store.create_seat_identity("emma", "emma", v::Owner{"made-up-owner"}, emma).ok());
    CHECK(store.create_seat_identity("ada", "ada", v::Owner{"made-up-owner"}, ada).ok());
    CHECK(store.accept_secret("emma", "DISCORD_TOKEN", v::SecretBytes(std::string_view(kToken)), emma).ok());
    ob::VaultSecretSource source(root.string());
    v::SecretBytes out;
    std::string why;
    CHECK_MSG(source.lease("emma", "DISCORD_TOKEN", out, why), why);
    CHECK(out.view_utf8() == kToken);
    CHECK(!source.lease("ada", "DISCORD_TOKEN", out, why));
    CHECK(out.empty());
    CHECK_MSG(has(why, "DISCORD_TOKEN") && !has(why, kToken), why);
    CHECK(!source.lease("nobody", "DISCORD_TOKEN", out, why));
    CHECK(has(why, "nobody"));
    std::filesystem::remove_all(root, ec);
}

// A lease from the vault the server keeps: seat keys wrapped, and a _MAS key in the registry. Catches a lease that
// opens the vault without the engine's wrapping-key store or mas_owner (every nexus_mail refused), one that makes a
// marker or wraps a seat key beside the engine's store, and one that goes on with another wrapping key.
void test_vault_source_wrapped() {
    namespace v = nexus::app::vault;
    const std::filesystem::path base = std::filesystem::current_path() / "vault-source-wrapped";
    std::error_code ec;
    std::filesystem::remove_all(base, ec);
    std::filesystem::create_directories(base, ec);
    const std::string root = (base / "vault").string();
    const std::filesystem::path marker = v::wrap_marker_path(root);
    const auto keys = std::make_shared<v::FileWrapKeyStore>((base / "wrap").string());
    v::PqIdentity emma;
    {
        v::VaultStore plain(root, "made-up-owner");
        CHECK(plain.load().ok());
        CHECK(plain.create_seat_identity("emma", "emma", v::Owner{"made-up-owner"}, emma).ok());
        CHECK(plain.accept_secret("emma", "MOX_EMMA", v::SecretBytes(std::string_view(kToken)), emma).ok());
        CHECK(plain.mint_identity_keys("emma", emma).ok());
    }
    ob::VaultSecretSource source(root, keys, "made-up-owner");
    v::SecretBytes out;
    std::string why;
    // Before the engine wrapped it: the lease opens it as it is and leaves the wrapping to the engine.
    CHECK_MSG(source.lease("emma", "MOX_EMMA", out, why), why);
    CHECK(out.view_utf8() == kToken);
    CHECK(!std::filesystem::exists(marker) && !std::filesystem::exists(base / "wrap"));

    {
        v::VaultStore engine_store(root, keys, "made-up-owner");
        CHECK(engine_store.load().ok() && engine_store.wraps_seat_keys());
    }
    CHECK_MSG(source.lease("emma", "MOX_EMMA", out, why), why);
    CHECK(out.view_utf8() == kToken);

    // Without the store, without the owner, and with a store that lacks the key: refused, and no key is made.
    ob::VaultSecretSource no_store(root, {}, "made-up-owner");
    CHECK(!no_store.lease("emma", "MOX_EMMA", out, why) && out.empty());
    CHECK_MSG(has(why, "wrapped") && !has(why, kToken), why);
    ob::VaultSecretSource no_owner(root, keys);
    CHECK(!no_owner.lease("emma", "MOX_EMMA", out, why) && out.empty());
    CHECK_MSG(has(why, "mas_owner"), why);
    ob::VaultSecretSource lost(root, std::make_shared<v::FileWrapKeyStore>((base / "empty").string()), "made-up-owner");
    CHECK(!lost.lease("emma", "MOX_EMMA", out, why) && out.empty());
    CHECK_MSG(has(why, "missing"), why);
    CHECK(!std::filesystem::exists(base / "empty"));
    std::filesystem::remove_all(base, ec);
}

// The backend this build links: OpenSSL where configure found 3.5 or later, else none, said by name. Catches a
// silent null backend, and a build that found OpenSSL but did not use it.
void test_no_backend_yet() {
    std::string why;
    const auto backend = ob::make_system_tls_backend(why);
#if defined(NEXUS_OUTBOUND_OPENSSL)
    CHECK_MSG(backend != nullptr && std::string(backend->name()) == "openssl", why);
#else
    CHECK(backend == nullptr);
    CHECK(has(why, "row 1.11"));
#endif
}

}  // namespace

int main() {
    test_plain_get();
    test_port_and_query();
    test_credential_header();
    test_classical_server_refused();
    test_other_handshake_refusals();
    test_name_and_offered_group();
    test_request_refusals();
    test_credential_json_body();
    test_credential_failures();
    test_redaction();
    test_deadline();
    test_cancel();
    test_bound();
    test_framing();
    test_io_failures();
    test_transport_adapter();
    test_async_job();
    test_vault_source();
    test_vault_source_wrapped();
    test_no_backend_yet();
    return check::finish("outbound_test");
}
