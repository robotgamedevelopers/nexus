// SecretBytes never leaves a secret in a block it frees: every heap block freed while the test watches is scanned for
// a synthetic secret, through a replaced global operator new/delete that records each block's size.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string_view>

#include "check.h"
#include "nexus/vault/types.h"

namespace {

constexpr char kSecret[] = "SYNTH-SECRET-5ecb17e5-grow-0123456789abcdef";
constexpr std::size_t kSecretLen = sizeof(kSecret) - 1;
constexpr std::size_t kHeader = 16;  // keeps the payload 16-byte aligned
bool g_watch = false;
int g_leaks = 0;

}  // namespace

void* operator new(std::size_t n) {
    auto* raw = static_cast<unsigned char*>(std::malloc(n + kHeader));
    if (raw == nullptr) throw std::bad_alloc();
    std::memcpy(raw, &n, sizeof n);
    return raw + kHeader;
}
void operator delete(void* p) noexcept {
    if (p == nullptr) return;
    unsigned char* raw = static_cast<unsigned char*>(p) - kHeader;
    std::size_t n = 0;
    std::memcpy(&n, raw, sizeof n);
    if (g_watch && n >= kSecretLen) {
        const auto* b = static_cast<const unsigned char*>(p);
        for (std::size_t i = 0; i + kSecretLen <= n; ++i) {
            if (std::memcmp(b + i, kSecret, kSecretLen) == 0) { ++g_leaks; break; }
        }
    }
    std::free(raw);
}
void operator delete(void* p, std::size_t) noexcept { operator delete(p); }

int main() {
    using nexus::app::vault::SecretBytes;
    // Grow past capacity: the old block must be wiped before it is freed.
    g_leaks = 0;
    g_watch = true;
    {
        SecretBytes s{std::string_view(kSecret, kSecretLen)};
        s.resize(4096);
        CHECK(s.size() == 4096 && std::memcmp(s.data(), kSecret, kSecretLen) == 0);
        for (std::size_t i = kSecretLen; i < s.size(); ++i) CHECK(s.data()[i] == 0);
        s.resize(1 << 16);
        CHECK(s.size() == (1u << 16) && std::memcmp(s.data(), kSecret, kSecretLen) == 0);
    }
    g_watch = false;
    std::printf("freed blocks still holding the secret after grow: %d\n", g_leaks);
    CHECK(g_leaks == 0);

    // Shrink, copy, move and clear never leave it either.
    g_leaks = 0;
    g_watch = true;
    {
        SecretBytes a{std::string_view(kSecret, kSecretLen)};
        SecretBytes b = a;
        SecretBytes c = std::move(b);
        c.resize(kSecretLen - 1);
        a.clear();
    }
    g_watch = false;
    std::printf("freed blocks still holding the secret after copy/move/shrink/clear: %d\n", g_leaks);
    CHECK(g_leaks == 0);
    return check::finish("vault_secret_wipe_test");
}
