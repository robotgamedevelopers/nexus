// Freed-heap check: no heap block freed while a seat identity is created may still hold the encoded private
// identity ("NXKEY-SECRET-V2-" followed by the base64 of the seat's seed). Global operator delete snapshots the
// 40 characters after the prefix in each freed block; afterwards they are compared with base64(seed[0..30)).
#include "nexus/vault/crypto.h"
#include "nexus/vault/vault.h"
#include "check.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <new>
#include <string>

#if defined(__APPLE__)
#include <malloc/malloc.h>
static std::size_t usable_size(void* p) { return malloc_size(p); }
#elif defined(_WIN32)
#include <malloc.h>
static std::size_t usable_size(void* p) { return _msize(p); }
#else
#include <malloc.h>
static std::size_t usable_size(void* p) { return malloc_usable_size(p); }
#endif

namespace {
bool g_armed = false;
char g_snap[64][41];
int g_nsnap = 0;

void inspect_freed(void* p) {
    if (!g_armed || p == nullptr) return;
    const std::size_t n = usable_size(p);
    const char* c = static_cast<const char*>(p);
    for (std::size_t i = 0; i + 16 + 40 <= n; ++i) {
        if (std::memcmp(c + i, "NXKEY-SECRET-V2-", 16) == 0 && g_nsnap < 64) {
            std::memcpy(g_snap[g_nsnap], c + i + 16, 40);
            g_snap[g_nsnap++][40] = 0;
        }
    }
}
} // namespace

void* operator new(std::size_t n) {
    void* p = std::malloc(n ? n : 1);
    if (p == nullptr) throw std::bad_alloc();
    return p;
}
void operator delete(void* p) noexcept {
    inspect_freed(p);
    std::free(p);
}
void operator delete(void* p, std::size_t) noexcept {
    inspect_freed(p);
    std::free(p);
}

int main() {
    using namespace nexus::app::vault;
    std::error_code ec;
    const std::filesystem::path root = std::filesystem::temp_directory_path() / "nexus_vault_wipe_test";
    std::filesystem::remove_all(root, ec);
    {
        VaultStore vs(root.string());
        CHECK_OK(vs.load());
        PqIdentity id;
        g_armed = true;
        const Status cs = vs.create_seat_identity("emma", "emma", Owner::glenn, id);
        g_armed = false;
        CHECK_OK(cs);
        const std::string want = crypto::base64_encode(id.seed.data(), 30, false).substr(0, 40);
        int left = 0;
        for (int i = 0; i < g_nsnap; ++i) {
            if (want == g_snap[i]) ++left;
        }
        std::printf("freed heap blocks still holding the seat's encoded private identity: %d\n", left);
        CHECK(left == 0);
    }
    std::filesystem::remove_all(root, ec);
    return check::finish("vault_wipe_test");
}
