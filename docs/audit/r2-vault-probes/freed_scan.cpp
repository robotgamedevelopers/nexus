// Audit round 2 probe (vault slice): freed-memory scan.
// Replaces global operator new/delete; on every delete it scans the freed block for registered canaries
// (a secret value, the base64 of a seat seed) and counts a hit against the current phase. A block that was
// wiped before free holds zeros and is no hit. Synthetic test values only; no real secret is used.
#include "nexus/vault/crypto.h"
#include "nexus/vault/format.h"
#include "nexus/vault/redactor.h"
#include "nexus/vault/vault.h"

#include <malloc/malloc.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <new>
#include <string>

using namespace nexus::app::vault;

namespace {
struct Canary { char bytes[64]; std::size_t len; };
Canary g_can[8];
int g_ncan = 0;
const char* g_phase = "init";
int g_hits[64];
const char* g_names[64];
int g_nphase = 0;
int g_cur = -1;
bool g_on = false;

void set_phase(const char* p) {
    g_phase = p;
    g_names[g_nphase] = p;
    g_hits[g_nphase] = 0;
    g_cur = g_nphase++;
}
void add_canary(const void* b, std::size_t n) {
    if (n > 64) n = 64;
    std::memcpy(g_can[g_ncan].bytes, b, n);
    g_can[g_ncan].len = n;
    ++g_ncan;
}
void scan(void* p) {
    if (!g_on || !p || g_cur < 0) return;
    const std::size_t sz = malloc_size(p);
    const char* c = static_cast<const char*>(p);
    for (int k = 0; k < g_ncan; ++k) {
        const std::size_t L = g_can[k].len;
        if (sz < L) continue;
        for (std::size_t i = 0; i + L <= sz; ++i) {
            if (c[i] == g_can[k].bytes[0] && std::memcmp(c + i, g_can[k].bytes, L) == 0) {
                ++g_hits[g_cur];
                return;
            }
        }
    }
}
} // namespace

void* operator new(std::size_t n) { void* p = std::malloc(n ? n : 1); if (!p) throw std::bad_alloc(); return p; }
void* operator new[](std::size_t n) { return ::operator new(n); }
void operator delete(void* p) noexcept { scan(p); std::free(p); }
void operator delete[](void* p) noexcept { scan(p); std::free(p); }
void operator delete(void* p, std::size_t) noexcept { scan(p); std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { scan(p); std::free(p); }

int main(int argc, char** argv) {
    const std::string root = argc > 1 ? argv[1] : "/tmp/audit-r2-vault/freed-root";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    // Synthetic canary: 40 bytes, not a real secret.
    static const char kVal[] = "CANARYxSYNTHETICxVALUEx0123456789abcdefQ";
    add_canary(kVal, 24);
    g_on = true;

    set_phase("control: std::string growth (must hit)");
    { std::string s(kVal); for (int i = 0; i < 6; ++i) s += s; }

    set_phase("SecretBytes::resize grow");
    { SecretBytes b{std::string_view(kVal)}; b.resize(4096); }

    set_phase("seal_vault_v2 (serialize_payload)");
    PqIdentity id;
    (void)generate_pq_identity(id);
    {
        VaultPayload pl;
        for (int i = 0; i < 20; ++i) pl.secrets["S" + std::to_string(i)] = SecretBytes(std::string_view(kVal));
        std::vector<std::uint8_t> blob;
        (void)seal_vault_v2("probe", {id.pub}, pl, blob, 256);
        set_phase("open_vault_v2");
        VaultPayload out;
        (void)open_vault_v2(blob, "probe", id, out);
    }

    {
        g_on = false;
        std::string text; text.reserve(256);
        text.append("prefix "); text.append(kVal); text.append(" middle "); text.append(kVal); text.append(" suffix");
        g_on = true;
        set_phase("Redactor add_secret");
        Redactor r;
        r.add_secret("P", SecretBytes(std::string_view(kVal)));
        set_phase("Redactor second add_secret (table copy)");
        r.add_secret("Q", SecretBytes(std::string_view("another-synthetic-value-xyz")));
        set_phase("Redactor scrub");
        { std::string o = r.scrub(text); }
        set_phase("StreamRedactor feed");
        {
            StreamRedactor sr(r);
            std::string acc;
            for (int i = 0; i < 400; ++i) acc += sr.feed("lorem ipsum dolor sit amet ");
            acc += sr.feed(std::string_view(kVal, 10));
            acc += sr.feed(std::string_view(kVal + 10, 30));
            acc += sr.finish();
        }
        set_phase("Redactor destroy");
        g_on = false;
        std::memset(text.data(), 0, text.size());
        g_on = true;
    }
    // Seat key: canary is the first 24 base64 chars of the seed as written into the .nxkey line.
    set_phase("VaultStore create_seat_identity");
    VaultStore vs(root);
    (void)vs.load();
    PqIdentity seat;
    (void)vs.create_seat_identity("probeseat", "probeai", Owner::glenn, seat);
    std::string seed_b64 = crypto::base64_encode(seat.seed.data(), 48, false);
    g_on = false;
    add_canary(seed_b64.data(), 24);
    std::memset(seed_b64.data(), 0, seed_b64.size());
    g_on = true;
    set_phase("VaultStore load_local_identity (key decode)");
    { PqIdentity again; (void)vs.load_local_identity("probeseat", again); }
    set_phase("VaultStore accept_secret");
    (void)vs.accept_secret("probeseat", "TOKEN", SecretBytes(std::string_view(kVal)), seat);
    set_phase("VaultStore unwrap_secret");
    { SecretBytes v; (void)vs.unwrap_secret("probeai", "probeseat", "TOKEN", seat, v); }
    set_phase("VaultStore rekey_seat (update_local_key)");
    {
        PqIdentity nid; (void)generate_pq_identity(nid);
        g_on = false;
        std::string nb = crypto::base64_encode(nid.seed.data(), 48, false);
        add_canary(nb.data(), 24);
        std::memset(nb.data(), 0, nb.size());
        g_on = true;
        (void)vs.rekey_seat("probeseat", seat, nid.pub.bech32, true, &nid);
    }
    g_on = false;
    int bad = 0;
    for (int i = 0; i < g_nphase; ++i) {
        std::printf("%-48s freed-unwiped-canary-blocks=%d\n", g_names[i], g_hits[i]);
        if (i > 0 && g_hits[i] > 0) ++bad;
    }
    std::printf("control_hit=%s phases_with_leaks=%d\n", g_hits[0] > 0 ? "yes" : "NO(probe broken)", bad);
    return 0;
}
