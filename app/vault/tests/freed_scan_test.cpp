// Audit r2 vault F1: no secret byte is handed back to the allocator unwiped (security.md: secrets are not held in
// memory longer than needed, judged by what is freed and zeroed, not by method).
//
// This test replaces the global operator new/delete. While a phase records, each freed block's bytes are copied into
// a test-owned buffer before the block goes back to the allocator. After the phase, the buffer is searched for
// canaries known only then (a value, a seat seed, its base64 as written to the key file). A block wiped before free
// holds zeros and leaves no canary. The control phase grows a std::string holding a canary and must be caught, so a
// harness that sees nothing cannot pass. All values are synthetic.
#include "nexus/vault/crypto.h"
#include "nexus/vault/format.h"
#include "nexus/vault/redactor.h"
#include "nexus/vault/vault.h"
#include "check.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <new>
#include <string>
#include <vector>

#if defined(__APPLE__)
#include <malloc/malloc.h>
#define NEXUS_FREED_SCAN 1
static std::size_t block_size(void* p) { return malloc_size(p); }
#elif defined(__linux__)
#include <malloc.h>
#define NEXUS_FREED_SCAN 1
static std::size_t block_size(void* p) { return malloc_usable_size(p); }
#endif

using namespace nexus::app::vault;

#if defined(NEXUS_FREED_SCAN)
namespace {

constexpr std::size_t kRecordBytes = 64u * 1024u * 1024u;
unsigned char* g_record = nullptr;
std::size_t g_used = 0;
bool g_on = false;
bool g_overflow = false;

void record_freed(void* p) {
    if (!g_on || p == nullptr || g_record == nullptr) return;
    const std::size_t n = block_size(p);
    if (g_used + n > kRecordBytes) {
        g_overflow = true;
        return;
    }
    std::memcpy(g_record + g_used, p, n);
    g_used += n;
}

} // namespace

void* operator new(std::size_t n) {
    void* p = std::malloc(n ? n : 1);
    if (!p) throw std::bad_alloc();
    return p;
}
void* operator new[](std::size_t n) { return ::operator new(n); }
void operator delete(void* p) noexcept { record_freed(p); std::free(p); }
void operator delete[](void* p) noexcept { record_freed(p); std::free(p); }
void operator delete(void* p, std::size_t) noexcept { record_freed(p); std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { record_freed(p); std::free(p); }

namespace {

struct Canary {
    std::vector<unsigned char> bytes;
};

// Building canaries is the test's own allocation, never recorded: the guard is the first local, so it is the last
// thing to go, after every local of the function that holds a canary.
struct RecordOff {
    bool was = g_on;
    RecordOff() { g_on = false; }
    ~RecordOff() { g_on = was; }
};

void start() {
    g_used = 0;
    g_overflow = false;
    g_on = true;
}

// Stops recording and counts the canaries found in what was freed.
int stop(const std::vector<Canary>& canaries) {
    g_on = false;
    CHECK(!g_overflow);
    int hits = 0;
    for (const auto& c : canaries) {
        const std::size_t L = c.bytes.size();
        for (std::size_t i = 0; L > 0 && i + L <= g_used; ++i) {
            if (g_record[i] == c.bytes[0] && std::memcmp(g_record + i, c.bytes.data(), L) == 0) {
                ++hits;
                i += L - 1;
            }
        }
    }
    std::memset(g_record, 0, g_used);
    g_used = 0;
    return hits;
}

Canary text(std::string_view s, std::size_t n = 24) {
    RecordOff off;
    Canary c;
    c.bytes.assign(s.begin(), s.begin() + static_cast<std::ptrdiff_t>(std::min(n, s.size())));
    return c;
}

// The seat seed as raw bytes and as the base64 run written into its .nxkey line.
std::vector<Canary> seed_canaries(const PqIdentity& id) {
    RecordOff off;
    std::vector<Canary> out;
    Canary raw;
    raw.bytes.assign(id.seed.data(), id.seed.data() + 24);
    out.push_back(raw);
    std::string b64 = crypto::base64_encode(id.seed.data(), 48, false);
    out.push_back(text(b64));
    wipe_memory(b64.data(), b64.size());
    return out;
}

void report(const char* what, int hits) {
    std::printf("%-58s freed blocks holding a secret: %d\n", what, hits);
    check::report(hits == 0, what, __FILE__, __LINE__, "secret bytes were freed without being wiped");
}

} // namespace

int main() {
    g_record = static_cast<unsigned char*>(std::malloc(kRecordBytes));
    if (!g_record) return 1;
    static const char kVal[] = "CANARY-synthetic-value-for-freed-scan-0123456789";
    const std::vector<Canary> val{text(kVal)};

    start();
    {
        std::string s(kVal);
        for (int i = 0; i < 6; ++i) s += s;
    }
    const int control = stop(val);
    std::printf("%-58s freed blocks holding a secret: %d\n", "control: std::string growth (must be caught)", control);
    CHECK(control > 0);

    start();
    {
        SecretBytes b{std::string_view(kVal)};
        b.resize(4096);
    }
    report("SecretBytes::resize growing", stop(val));

    PqIdentity id;
    CHECK_OK(generate_pq_identity(id));
    std::vector<std::uint8_t> blob;
    start();
    {
        VaultPayload pl;
        for (int i = 0; i < 24; ++i) pl.secrets["S" + std::to_string(i)] = SecretBytes(std::string_view(kVal));
        CHECK_OK(seal_vault_v2("probe", {id.pub}, pl, blob, 256));
    }
    report("seal_vault_v2 (payload serialization)", stop(val));

    start();
    {
        VaultPayload out;
        CHECK_OK(open_vault_v2(blob, "probe", id, out));
    }
    report("open_vault_v2", stop(val));

    start();
    {
        Redactor r;
        r.add_secret("P", SecretBytes(std::string_view(kVal)));
        r.add_secret("Q", SecretBytes(std::string_view("another-synthetic-value-xyz-0123")));
    }
    report("Redactor::add_secret (needle table)", stop(val));

    const std::vector<Canary> id_canaries = seed_canaries(id);
    start();
    {
        const std::string encoded = encode_private_identity(id);
        PqIdentity back;
        CHECK_OK(decode_private_identity(encoded, back));
        CHECK(back.pub.bech32 == id.pub.bech32);
        g_on = false;
        wipe_memory(const_cast<char*>(encoded.data()), encoded.size());
        g_on = true;
    }
    report("encode/decode_private_identity", stop(id_canaries));

    std::error_code ec;
    const auto root = std::filesystem::temp_directory_path() / "nexus_vault_freed_scan";
    std::filesystem::remove_all(root, ec);
    VaultStore vs(root.string());
    CHECK_OK(vs.load());
    PqIdentity seat;
    start();
    CHECK_OK(vs.create_seat_identity("probeseat", "probeai", Owner::glenn, seat));
    report("VaultStore::create_seat_identity", stop(seed_canaries(seat)));

    const std::vector<Canary> seat_canaries = seed_canaries(seat);
    start();
    {
        PqIdentity again;
        CHECK_OK(vs.load_local_identity("probeseat", again));
    }
    report("VaultStore::load_local_identity", stop(seat_canaries));

    start();
    CHECK_OK(vs.accept_secret("probeseat", "TOKEN", SecretBytes(std::string_view(kVal)), seat));
    {
        SecretBytes v;
        CHECK_OK(vs.unwrap_secret("probeai", "probeseat", "TOKEN", seat, v));
    }
    report("VaultStore::accept_secret + unwrap_secret", stop(val));

    PqIdentity next;
    CHECK_OK(generate_pq_identity(next));
    std::vector<Canary> rekey_canaries = seed_canaries(next);
    for (auto& c : seed_canaries(seat)) rekey_canaries.push_back(c);
    rekey_canaries.push_back(val[0]);
    start();
    CHECK_OK(vs.rekey_seat("probeseat", seat, next.pub.bech32, true, &next));
    report("VaultStore::rekey_seat (update_local_key)", stop(rekey_canaries));
    std::filesystem::remove_all(root, ec);
    std::free(g_record);
    return check::finish("vault_freed_scan_test");
}
#else
int main() {
    std::printf("vault_freed_scan_test: no allocator block size on this platform; skipped\n");
    CHECK(true);
    return check::finish("vault_freed_scan_test");
}
#endif
