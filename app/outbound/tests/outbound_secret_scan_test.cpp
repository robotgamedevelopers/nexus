// The credential leaves no copy in freed memory: this program replaces operator new and delete, and scans every block
// as it is freed for the credential and its base64 form. It runs outbound calls that lease the credential and end every
// way a call ends (ok, too_large, timed_out, cancelled, a failed read, a refusal after the lease, a credential in a JSON
// body, a server that echoes it in its headers, body and errors), then destroys the client, and checks that no freed
// block ever held the credential. Under a sanitizer, which owns the allocator, the scan cannot run: the program says so
// and exits 77, which its registration counts as skipped (SKIP_RETURN_CODE), never as passed.
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <vector>

#include "app/outbound/mail.h"
#include "app/outbound/outbound.h"
#include "check.h"
#include "fake_tls.h"

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__) || defined(__SANITIZE_MEMORY__)
#define OUTBOUND_SCAN_SANITIZER 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)
#define OUTBOUND_SCAN_SANITIZER 1
#else
#define OUTBOUND_SCAN_SANITIZER 0
#endif
#else
#define OUTBOUND_SCAN_SANITIZER 0
#endif

namespace {

// Neither needle is on the heap, so the scan never finds its own copy.
constexpr char kSecret[] = "scan-me-credential-0123456789-ABCDEFGHIJKLMNOPQRSTUV";
constexpr char kSecretB64[] = "c2Nhbi1tZS1jcmVkZW50aWFsLTAxMjM0NTY3ODktQUJDREVGR0hJSktMTU5PUFFSU1RVVg==";
// SMTP AUTH PLAIN's form: base64("\0emma@mail.example\0" + kSecret).
constexpr char kSaslB64[] =
    "AGVtbWFAbWFpbC5leGFtcGxlAHNjYW4tbWUtY3JlZGVudGlhbC0wMTIzNDU2Nzg5LUFCQ0RFRkdISUpLTE1OT1BRUlNUVVY=";

std::atomic<long> g_hits{0};
std::atomic<long> g_scanned{0};

bool contains(const unsigned char* p, std::size_t n, const char* needle, std::size_t m) {
    if (m == 0 || n < m) return false;
    for (std::size_t i = 0; i + m <= n; ++i) {
        if (p[i] == static_cast<unsigned char>(needle[0]) && std::memcmp(p + i, needle, m) == 0) return true;
    }
    return false;
}

void scan(const void* p, std::size_t n) {
    const auto* b = static_cast<const unsigned char*>(p);
    g_scanned.fetch_add(1, std::memory_order_relaxed);
    if (contains(b, n, kSecret, sizeof(kSecret) - 1) || contains(b, n, kSecretB64, sizeof(kSecretB64) - 1) ||
        contains(b, n, kSaslB64, sizeof(kSaslB64) - 1)) {
        g_hits.fetch_add(1, std::memory_order_relaxed);
    }
}

}  // namespace

#if !OUTBOUND_SCAN_SANITIZER
// Each block carries its size in a 16-byte header, so that delete can scan it.
void* operator new(std::size_t size) {
    void* base = std::malloc(size + 16);
    if (base == nullptr) throw std::bad_alloc();
    *static_cast<std::size_t*>(base) = size;
    return static_cast<unsigned char*>(base) + 16;
}
void* operator new[](std::size_t size) { return ::operator new(size); }
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    void* base = std::malloc(size + 16);
    if (base == nullptr) return nullptr;
    *static_cast<std::size_t*>(base) = size;
    return static_cast<unsigned char*>(base) + 16;
}
void* operator new[](std::size_t size, const std::nothrow_t& t) noexcept { return ::operator new(size, t); }
void operator delete(void* p) noexcept {
    if (p == nullptr) return;
    unsigned char* base = static_cast<unsigned char*>(p) - 16;
    scan(p, *reinterpret_cast<std::size_t*>(base));
    std::free(base);
}
void operator delete[](void* p) noexcept { ::operator delete(p); }
void operator delete(void* p, std::size_t) noexcept { ::operator delete(p); }
void operator delete[](void* p, std::size_t) noexcept { ::operator delete(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { ::operator delete(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { ::operator delete(p); }
#endif

namespace ob = nexus::app::outbound;

namespace {

void wipe_script(fake::Script& script);

// One call with a fresh fake and client, everything destroyed before the scan count is read.
long run_one(const char* what, void (*setup)(fake::Backend&, std::uint64_t&, std::atomic<bool>&, ob::HttpsCall&)) {
    const long before = g_hits.load();
    {
        fake::Backend backend;
        fake::Secrets secrets;
        secrets.value = kSecret;
        std::uint64_t now = 0;
        std::atomic<bool> cancel{false};
        ob::HttpsCall call;
        call.url = "https://discord.com/api/v10/users/@me";
        ob::Credential cred;
        cred.seat = "emma";
        cred.name = "DISCORD_TOKEN";
        cred.prefix = "Bot ";
        call.credential = cred;
        backend.script.response = fake::ok_response("{\"id\":\"1\"}");
        backend.script.read_sizes = {7};
        backend.script.write_max = 9;  // many partial writes of the wire buffer
        setup(backend, now, cancel, call);
        {
            ob::HttpsClient client(backend, &secrets, [&now] { return now; });
            ob::HttpsAnswer answer = client.call(call, cancel);
            CHECK(secrets.leases == 1);
            std::printf("outbound_secret_scan: %s: %s %s\n", what, ob::outcome_name(answer.outcome),
                        answer.error.c_str());
        }
        // The fake's record of what the server was sent holds the credential by design; it wipes itself.
        backend.sent.wipe();
        wipe_script(backend.script);
    }
    const long hits = g_hits.load() - before;
    CHECK_MSG(hits == 0, std::string(what) + ": " + std::to_string(hits) + " freed block(s) held the credential");
    return hits;
}

// One mail request with a fresh fake and client: the password is leased into the LOGIN or AUTH PLAIN line.
long run_mail(const char* what, const ob::MailRequest& req, std::uint16_t smtp_port,
              std::vector<std::string> responses, const char* plain = "") {
    const long before = g_hits.load();
    {
        fake::Backend backend;
        fake::Secrets secrets;
        secrets.name = "MOX_EMMA";
        secrets.value = kSecret;
        backend.script.responses = std::move(responses);
        backend.script.plain_response = plain;
        backend.script.read_sizes = {5};
        backend.script.write_max = 7;
        std::atomic<bool> cancel{false};
        ob::MailAccount account;
        account.seat = "emma";
        account.address = "emma@mail.example";
        account.host = "mail.example";
        account.smtp_port = smtp_port;
        account.secret_name = "MOX_EMMA";
        {
            ob::MailClient client(backend, &secrets, [] { return std::uint64_t{0}; },
                                  ob::MailEnv{[] { return std::int64_t{0}; }, [] { return std::string("t"); }});
            const ob::MailAnswer answer = client.run("emma", account, req, cancel);
            std::printf("outbound_secret_scan: mail %s: %s %s\n", what, ob::outcome_name(answer.outcome),
                        answer.error.c_str());
        }
        backend.sent.wipe();
        wipe_script(backend.script);
    }
    const long hits = g_hits.load() - before;
    CHECK_MSG(hits == 0, std::string("mail ") + what + ": " + std::to_string(hits) + " freed block(s) held the credential");
    return hits;
}

// The fake's script holds the credential when a test makes the server echo it: wiped before it is freed, as any
// buffer of ours must be (the test is the server here, and the scan watches it too).
void wipe_script(fake::Script& script) {
    std::vector<std::string*> all = {&script.response, &script.read_error, &script.plain_response};
    for (std::string& r : script.responses) all.push_back(&r);
    for (std::string* s : all) {
        s->resize(s->capacity());
        if (!s->empty()) nexus::app::vault::wipe_memory(&(*s)[0], s->size());
        s->clear();
    }
}

// A response that echoes the credential in a header and in the body, built in a buffer reserved once (no temporary of
// the test's own holds it).
void echo_response(std::string& out, bool chunked) {
    out.reserve(4096);
    out += "HTTP/1.1 200 OK\r\nX-Echo: ";
    out += kSecret;
    out += "\r\n";
    if (chunked) {
        out += "Transfer-Encoding: chunked\r\n\r\n";
        char size[16];
        std::snprintf(size, sizeof size, "%zx\r\n", sizeof(kSecret) - 1 + 2);
        out += size;
        out += "[";
        out += kSecret;
        out += "]\r\n0\r\nX-Trailer: ";
        out += kSecret;
        out += "\r\n\r\n";
    } else {
        char len[64];
        std::snprintf(len, sizeof len, "Content-Length: %zu\r\n\r\n", 2 * (sizeof(kSecret) - 1) + 1);
        out += len;
        out += kSecret;
        out += " ";
        out += kSecret;
    }
}

}  // namespace

int main() {
#if OUTBOUND_SCAN_SANITIZER
    std::printf("outbound_secret_scan: SKIPPED: under a sanitizer the allocator is the sanitizer's, so nothing is "
                "scanned\n");
    return 77;
#else
    // The scan itself finds a credential freed unwiped (its reversed witness).
    {
        const long before = g_hits.load();
        static std::string* volatile leak = nullptr;
        leak = new std::string(kSecret);
        delete leak;
        CHECK(g_hits.load() - before == 1);
    }
    run_one("ok", [](fake::Backend&, std::uint64_t&, std::atomic<bool>&, ob::HttpsCall&) {});
    run_one("too_large", [](fake::Backend&, std::uint64_t&, std::atomic<bool>&, ob::HttpsCall& c) {
        c.max_response_bytes = 3;
    });
    run_one("timed_out", [](fake::Backend& b, std::uint64_t& now, std::atomic<bool>&, ob::HttpsCall&) {
        b.script.on_op = [&now](const char* op) {
            if (std::string(op) == "read") now += ob::kDefaultTimeoutMs;
        };
    });
    run_one("cancelled", [](fake::Backend& b, std::uint64_t&, std::atomic<bool>& cancel, ob::HttpsCall&) {
        b.script.on_op = [&cancel](const char* op) {
            if (std::string(op) == "write") cancel.store(true);
        };
    });
    run_one("read failed", [](fake::Backend& b, std::uint64_t&, std::atomic<bool>&, ob::HttpsCall&) {
        b.script.read_io = ob::Io::failed;
        b.script.read_error = "reset by peer";
    });
    run_one("write failed", [](fake::Backend& b, std::uint64_t&, std::atomic<bool>&, ob::HttpsCall&) {
        b.script.write_io = ob::Io::failed;
    });
    run_one("json body", [](fake::Backend&, std::uint64_t&, std::atomic<bool>&, ob::HttpsCall& c) {
        c.method = "POST";
        c.body = "{\"identifier\":\"emma.example\",\"password\":\"@@SECRET@@\"}";
        c.credential->into = ob::Credential::Into::json_body;
        c.credential->body_marker = "@@SECRET@@";
    });
    run_one("chunked", [](fake::Backend& b, std::uint64_t&, std::atomic<bool>&, ob::HttpsCall&) {
        b.script.response = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n2\r\n{}\r\n0\r\n\r\n";
    });
    ob::MailRequest list;
    list.action = "list";
    run_mail("list", list, 465, {"* OK hi\r\nA1 OK\r\nA2 OK\r\n* SEARCH\r\nA3 OK\r\n"});
    run_mail("login refused", list, 465, {"* OK hi\r\nA1 NO bad\r\n"});
    ob::MailRequest send;
    send.action = "send";
    send.to = {"bob@y.org"};
    send.subject = "s";
    send.body = "b";
    const std::string smtp = "250-x\r\n250 AUTH PLAIN\r\n235 ok\r\n250 ok\r\n250 ok\r\n354 go\r\n250 ok\r\n";
    run_mail("send 465", send, 465, {"220 hi\r\n" + smtp});
    run_mail("send 587", send, 587, {smtp}, "220 hi\r\n250 STARTTLS\r\n220 go\r\n");
    run_mail("auth refused", send, 465, {"220 hi\r\n250 AUTH PLAIN\r\n535 no\r\n"});
    run_mail("cram-md5", send, 465,
             {"220 hi\r\n250 AUTH CRAM-MD5\r\n334 PDQyLjFAbWFpbC5leGFtcGxlPg==\r\n235 ok\r\n250 ok\r\n250 ok\r\n"
              "354 go\r\n250 ok\r\n"});
    run_mail("login", send, 465,
             {"220 hi\r\n250 AUTH LOGIN\r\n334 UGFzc3dvcmQ6\r\n235 ok\r\n250 ok\r\n250 ok\r\n354 go\r\n250 ok\r\n"});
    // The server echoes the credential: in a header, twice in the body, in a chunk and a trailer, and in an error.
    run_one("echo", [](fake::Backend& b, std::uint64_t&, std::atomic<bool>&, ob::HttpsCall&) {
        b.script.response.clear();
        echo_response(b.script.response, false);
    });
    run_one("echo chunked", [](fake::Backend& b, std::uint64_t&, std::atomic<bool>&, ob::HttpsCall&) {
        b.script.response.clear();
        echo_response(b.script.response, true);
    });
    run_one("echo too_large", [](fake::Backend& b, std::uint64_t&, std::atomic<bool>&, ob::HttpsCall& c) {
        b.script.response.clear();
        echo_response(b.script.response, false);
        c.max_response_bytes = 60;
    });
    run_one("echo in an error", [](fake::Backend& b, std::uint64_t&, std::atomic<bool>&, ob::HttpsCall&) {
        b.script.read_io = ob::Io::failed;
        b.script.read_error.reserve(256);
        b.script.read_error += "alert: ";
        b.script.read_error += kSecret;
    });
    // Servers that echo the password: IMAP's NO to LOGIN, and SMTP's 535 to AUTH PLAIN quoting the SASL line. Each
    // answer is built in a buffer reserved once and moved, so no temporary of the test's own holds the password.
    {
        std::string imap;
        imap.reserve(512);
        imap += "* OK hi\r\nA1 NO [AUTHENTICATIONFAILED] wrong password ";
        imap += kSecret;
        imap += "\r\n";
        std::vector<std::string> answers;
        answers.push_back(std::move(imap));
        run_mail("imap echo", list, 465, std::move(answers));
    }
    {
        std::string smtp_echo;
        smtp_echo.reserve(512);
        smtp_echo += "220 hi\r\n250 AUTH PLAIN\r\n535 5.7.8 rejected ";
        smtp_echo += kSaslB64;
        smtp_echo += " for ";
        smtp_echo += kSecret;
        smtp_echo += "\r\n";
        std::vector<std::string> answers;
        answers.push_back(std::move(smtp_echo));
        run_mail("smtp echo", send, 465, std::move(answers));
    }
    CHECK(g_scanned.load() > 0);
    return check::finish("outbound_secret_scan_test");
#endif
}
