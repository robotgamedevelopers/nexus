// A renewal leaves no token in freed memory: this program replaces operator new and delete and scans every block as it
// is freed for the old and the new tokens. It renews over the real vault store and the real HTTPS client, once granted,
// once with its answer lost, once refused, and reads what a start is handed. Under a sanitizer, which owns the
// allocator, the scan cannot run: the program says so and exits 77, counted as skipped, never as passed.
#include "app/engine/claude_token.h"
#include "app/outbound/tests/check.h"
#include "app/outbound/tests/fake_tls.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <new>
#include <string>

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__) || defined(__SANITIZE_MEMORY__)
#define RENEWAL_SCAN_SANITIZER 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)
#define RENEWAL_SCAN_SANITIZER 1
#else
#define RENEWAL_SCAN_SANITIZER 0
#endif
#else
#define RENEWAL_SCAN_SANITIZER 0
#endif

namespace {

// None of these is on the heap, so the scan never finds a copy of its own.
constexpr const char* kNeedles[] = {"made-up-old-access-for-the-scan-0123456789", "made-up-old-refresh-for-the-scan-0123456789",
                                    "made-up-new-access-for-the-scan-0123456789", "made-up-new-refresh-for-the-scan-0123456789"};
constexpr char kRecord[] =
    "{\"version\":1,\"email\":\"a@b.test\",\"credential\":{\"accessToken\":\"made-up-old-access-for-the-scan-0123456789\","
    "\"refreshToken\":\"made-up-old-refresh-for-the-scan-0123456789\",\"expiresAt\":2000000,\"scopes\":[\"user:inference\"]}}";
constexpr char kCli[] =
    "{BASE_API_URL:\"https://api.anthropic.com\",TOKEN_URL:\"https://platform.claude.com/v1/oauth/token\","
    "CLIENT_ID:\"00000000-1111-2222-3333-444444444444\"}";
constexpr char kGrant[] =
    "HTTP/1.1 200 OK\r\nContent-Length: 154\r\n\r\n"
    "{\"access_token\":\"made-up-new-access-for-the-scan-0123456789\",\"expires_in\":28800,"
    "\"refresh_token\":\"made-up-new-refresh-for-the-scan-0123456789\",\"scope\":\"x\"}";
constexpr char kRefusal[] = "HTTP/1.1 429 Too Many Requests\r\nContent-Length: 2\r\n\r\n{}";

std::atomic<bool> g_on{false};
std::atomic<long> g_hits{0};

void scan(const void* p, std::size_t n) {
    if (!g_on.load(std::memory_order_relaxed)) return;
    const auto* b = static_cast<const unsigned char*>(p);
    for (const char* needle : kNeedles) {
        const std::size_t m = std::strlen(needle);
        for (std::size_t i = 0; i + m <= n; ++i) {
            if (b[i] == static_cast<unsigned char>(needle[0]) && std::memcmp(b + i, needle, m) == 0) {
                g_hits.fetch_add(1, std::memory_order_relaxed);
                break;
            }
        }
    }
}

}  // namespace

#if !RENEWAL_SCAN_SANITIZER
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

namespace {

using namespace nexus::app;
namespace fs = std::filesystem;

constexpr const char* kName = "ACCT_WORK_VERIFIED_CLAUDE_JSON";

engine::RenewalOutcome renew_once(const std::string& root, const char* answer, bool lost, double now) {
    fake::Backend backend;
    backend.script.response = answer;  // the server's own copy: wiped below, before the scan would see it freed
    backend.script.read_sizes = {7};
    backend.script.write_max = 9;
    if (lost) backend.script.read_io = outbound::Io::failed;
    engine::RenewalOutcome outcome;
    {
        engine::VaultClaudeSignInStore store({root, nullptr, {}, "work", {"server"}}, {});
        engine::HttpsTokenEndpoint endpoint(backend, [] { return std::uint64_t{0}; });
        const std::atomic<bool> never{false};
        const auto r = engine::renew_claude_sign_in(
            {store, endpoint, [] { return drivers::claude_renewal::read_claude_oauth_settings(kCli); }, {}},
            {false, false, now, "A@b.test"}, never);
        outcome = r.outcome;
        std::printf("claude_renewal_scan: %s %s\n", std::string(engine::renewal_outcome_name(r.outcome)).c_str(),
                    r.why.c_str());
    }
    backend.sent.wipe();
    vault::wipe_memory(backend.script.response.data(), backend.script.response.size());
    return outcome;
}

}  // namespace

int main() {
#if RENEWAL_SCAN_SANITIZER
    std::printf("claude_renewal_scan: SKIPPED: a sanitizer owns the allocator\n");
    return 77;
#else
    const std::string root = "scan/vault";
    fs::remove_all("scan");
    fs::create_directories("scan");
    vault::VaultStore store(root);
    vault::PqIdentity id;
    CHECK(store.load().ok() && store.create_seat_identity("server", "server", vault::parse_owner("pat"), id, false, true).ok());

    // The scan finds a copy that is left: it is not empty.
    g_on = true;
    { std::string* kept = new std::string(kNeedles[0]); delete kept; }
    CHECK(g_hits.exchange(0) > 0);

    CHECK(store.accept_secret("server", kName, vault::SecretBytes(std::string_view(kRecord)), id).ok());
    CHECK(renew_once(root, kRefusal, false, 2000000) == engine::RenewalOutcome::deferred);
    CHECK(renew_once(root, kGrant, false, 2000000) == engine::RenewalOutcome::renewed);
    CHECK(renew_once(root, "", true, 2000000 + 5.0 * 3600000) == engine::RenewalOutcome::deferred);
    {
        const auto start = engine::verified_start(store, "work", {{}, {"work"}, "a@b.test"}, 2000000);
        CHECK(start.is == engine::VerifiedStart::Is::token);
        CHECK(start.signed_in.access_token.view_utf8() == kNeedles[2]);
    }
    CHECK_MSG(g_hits.load() == 0, std::to_string(g_hits.load()) + " freed block(s) held a token");
    g_on = false;
    return check::finish("claude_renewal_scan_test");
#endif
}
