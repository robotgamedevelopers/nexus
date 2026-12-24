// FUNCTIONAL (label functional, macOS only): the vault's keychain store against the real login keychain. It uses a
// service of its own, never the server's, and removes its item at the end. It needs an unlocked login keychain (a
// person's login session); it is not a unit test and no pull-request job runs it.

#include "nexus/vault/wrap.h"
#include "nexus/vault/wrap_platform.h"
#include "check.h"

#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>

#include <cstring>
#include <memory>
#include <string>

#include <pwd.h>
#include <unistd.h>

using namespace nexus::app::vault;

namespace {

const char kTestService[] = "com.robotgamedevelopers.nexus.vault-wrap.functional-test";

void remove_item(const std::string& id) {
    CFStringRef service = CFStringCreateWithCString(kCFAllocatorDefault, kTestService, kCFStringEncodingUTF8);
    CFStringRef account = CFStringCreateWithCString(kCFAllocatorDefault, id.c_str(), kCFStringEncodingUTF8);
    CFMutableDictionaryRef q = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks,
                                                         &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(q, kSecClass, kSecClassGenericPassword);
    CFDictionarySetValue(q, kSecAttrService, service);
    CFDictionarySetValue(q, kSecAttrAccount, account);
    (void)SecItemDelete(q);
    CFRelease(q);
    CFRelease(account);
    CFRelease(service);
}

} // namespace

int main() {
    const struct passwd* pw = ::getpwuid(::geteuid());
    if (pw == nullptr || pw->pw_dir == nullptr) {
        std::fprintf(stderr, "vault_keychain_functional_test: no home for this user\n");
        return 1;
    }
    KeychainWrapKeyStore store(std::string(pw->pw_dir) + "/Library/Keychains/login.keychain-db", kTestService);
    std::string id;
    CHECK_OK(new_wrap_id(id));
    SecretBytes key, got;
    CHECK_OK(new_wrap_key(key));
    std::string why;
    CHECK(store.read(id, got, why) == WrapRead::missing);
    CHECK(store.add(id, key, why));
    CHECK(store.read(id, got, why) == WrapRead::found);
    CHECK(got.size() == key.size() && std::memcmp(got.data(), key.data(), key.size()) == 0);
    SecretBytes other;
    CHECK_OK(new_wrap_key(other));
    CHECK(!store.add(id, other, why));
    CHECK(why.find("not written over") != std::string::npos);
    CHECK(store.read(id, got, why) == WrapRead::found);
    CHECK(std::memcmp(got.data(), key.data(), key.size()) == 0);
    remove_item(id);
    CHECK(store.read(id, got, why) == WrapRead::missing);
    // A keychain file that is not there is a failure, never "missing": no key is made in some other keychain.
    KeychainWrapKeyStore absent(std::string(pw->pw_dir) + "/Library/Keychains/no-such.keychain-db", kTestService);
    CHECK(absent.read(id, got, why) == WrapRead::failed);
    CHECK(!absent.add(id, key, why));
    return check::finish("vault_keychain_functional_test");
}
