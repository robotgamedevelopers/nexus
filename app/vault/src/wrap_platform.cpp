#include "nexus/vault/wrap_platform.h"

#include <cstdlib>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <pwd.h>
#include <unistd.h>
#endif

namespace nexus::app::vault {
namespace {

// The login user's home from the user database, not from $HOME.
std::string login_home() {
#if defined(_WIN32)
    return {};
#else
    struct passwd pw {};
    struct passwd* found = nullptr;
    std::vector<char> buf(16384);
    if (::getpwuid_r(::geteuid(), &pw, buf.data(), buf.size(), &found) != 0 || found == nullptr ||
        found->pw_dir == nullptr) {
        return {};
    }
    return found->pw_dir;
#endif
}

} // namespace

Status make_server_wrap_key_store(std::string_view state_dir, std::shared_ptr<WrapKeyStore>& out) {
    out.reset();
    const char* env_dir = std::getenv("NEXUS_VAULT_WRAP_DIR");
#if defined(__APPLE__)
    constexpr bool apple = true;
#else
    constexpr bool apple = false;
#endif
    WrapLocation loc;
    if (Status rs = resolve_wrap_location(state_dir, env_dir ? env_dir : "", login_home(), apple, loc); !rs.ok()) {
        return rs;
    }
    switch (loc.kind) {
    case WrapLocation::Kind::keychain:
#if defined(__APPLE__)
        out = std::make_shared<KeychainWrapKeyStore>();
        return Status::success();
#else
        return Status::fail(ErrorCode::invalid_argument, "no keychain on this platform");
#endif
    case WrapLocation::Kind::file:
        out = std::make_shared<FileWrapKeyStore>(loc.dir);
        return Status::success();
    }
    return Status::fail(ErrorCode::invalid_argument, "unknown wrapping-key location");
}

} // namespace nexus::app::vault
