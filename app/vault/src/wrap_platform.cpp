#include "nexus/vault/wrap_platform.h"

#include <string>
#include <vector>

#if defined(__APPLE__)
#include <pwd.h>
#include <unistd.h>
#endif

namespace nexus::app::vault {
namespace {

#if defined(__APPLE__)
// The login user's home from the user database, not from $HOME (the keychain's file is pinned by it).
std::string login_home() {
    struct passwd pw {};
    struct passwd* found = nullptr;
    std::vector<char> buf(16384);
    if (::getpwuid_r(::geteuid(), &pw, buf.data(), buf.size(), &found) != 0 || found == nullptr ||
        found->pw_dir == nullptr) {
        return {};
    }
    return found->pw_dir;
}
#endif

} // namespace

Status make_server_wrap_key_store(std::string_view state_dir, std::shared_ptr<WrapKeyStore>& out) {
    out.reset();
    WrapLocation loc;
    if (Status rs = server_wrap_location(state_dir, loc); !rs.ok()) return rs;
    switch (loc.kind) {
    case WrapLocation::Kind::keychain: {
#if defined(__APPLE__)
        const std::string home = login_home();
        if (home.empty()) {
            return Status::fail(ErrorCode::io_error, "NEXUS_VAULT_WRAP=keychain: no home for this user in the user "
                                                     "database, so no login keychain to pin");
        }
        out = std::make_shared<KeychainWrapKeyStore>(home + "/Library/Keychains/login.keychain-db");
        return Status::success();
#else
        return Status::fail(ErrorCode::invalid_argument, "no keychain on this platform");
#endif
    }
    case WrapLocation::Kind::file:
        out = std::make_shared<FileWrapKeyStore>(loc.dir);
        return Status::success();
    }
    return Status::fail(ErrorCode::invalid_argument, "unknown wrapping-key location");
}

} // namespace nexus::app::vault
