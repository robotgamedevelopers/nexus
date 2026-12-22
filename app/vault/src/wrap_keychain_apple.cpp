// The macOS login keychain as the store of the vault's wrapping keys (nexus/vault/wrap_platform.h says why the
// keychain). Not unit tested: that would reach the person's keychain. The open pass over it is, with a fake store
// (tests/vault_wrap_test.cpp); tests/vault_keychain_functional_test.cpp reaches the real keychain and is labelled
// functional.

#include "nexus/vault/wrap_platform.h"

#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>

#include <string>

namespace nexus::app::vault {
namespace {

// A CoreFoundation object released at the end of its scope.
template <typename T>
class Cf {
public:
    explicit Cf(T ref = nullptr) : ref_(ref) {}
    ~Cf() {
        if (ref_ != nullptr) CFRelease(ref_);
    }
    Cf(const Cf&) = delete;
    Cf& operator=(const Cf&) = delete;
    T get() const { return ref_; }

private:
    T ref_;
};

CFStringRef cf_string(std::string_view s) {
    return CFStringCreateWithBytes(kCFAllocatorDefault, reinterpret_cast<const UInt8*>(s.data()), CFIndex(s.size()),
                                   kCFStringEncodingUTF8, false);
}

std::string status_text(OSStatus status) {
    std::string text = "OSStatus " + std::to_string(int(status));
    Cf<CFStringRef> message(SecCopyErrorMessageString(status, nullptr));
    if (message.get() != nullptr) {
        char buffer[256] = "";
        if (CFStringGetCString(message.get(), buffer, sizeof buffer, kCFStringEncodingUTF8)) {
            text += std::string(" (") + buffer + ")";
        }
    }
    return text;
}

// The item: a generic password by service and account. Not synchronizable: never in iCloud Keychain.
CFMutableDictionaryRef item_query(CFStringRef service, CFStringRef account) {
    CFMutableDictionaryRef q = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks,
                                                         &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(q, kSecClass, kSecClassGenericPassword);
    CFDictionarySetValue(q, kSecAttrService, service);
    CFDictionarySetValue(q, kSecAttrAccount, account);
    return q;
}

} // namespace

std::string KeychainWrapKeyStore::where(std::string_view id) const {
    return "the login keychain (service " + service_ + ", account " + std::string(id) + ")";
}

WrapRead KeychainWrapKeyStore::read(std::string_view id, SecretBytes& key_out, std::string& why) {
    key_out.clear();
    Cf<CFStringRef> service(cf_string(service_));
    Cf<CFStringRef> account(cf_string(id));
    Cf<CFMutableDictionaryRef> q(item_query(service.get(), account.get()));
    CFDictionarySetValue(q.get(), kSecReturnData, kCFBooleanTrue);
    CFDictionarySetValue(q.get(), kSecMatchLimit, kSecMatchLimitOne);
    CFTypeRef found = nullptr;
    const OSStatus status = SecItemCopyMatching(q.get(), &found);
    Cf<CFTypeRef> data(found);
    if (status == errSecItemNotFound) return WrapRead::missing;
    if (status != errSecSuccess) {
        why = status_text(status);
        return WrapRead::failed;
    }
    if (found == nullptr || CFGetTypeID(found) != CFDataGetTypeID()) {
        why = "the keychain's item has no data";
        return WrapRead::failed;
    }
    const auto bytes = static_cast<CFDataRef>(found);
    if (CFDataGetLength(bytes) != CFIndex(kWrapKeyBytes)) {
        why = "the keychain's item is not a wrapping key";
        return WrapRead::failed;
    }
    // The copy CoreFoundation returned cannot be wiped (CFData is immutable); it is released at once.
    key_out.assign(CFDataGetBytePtr(bytes), kWrapKeyBytes);
    return WrapRead::found;
}

bool KeychainWrapKeyStore::add(std::string_view id, const SecretBytes& key, std::string& why) {
    if (key.size() != kWrapKeyBytes) {
        why = "malformed wrapping key";
        return false;
    }
    Cf<CFStringRef> service(cf_string(service_));
    Cf<CFStringRef> account(cf_string(id));
    Cf<CFStringRef> label(cf_string("nexus vault wrapping key"));
    Cf<CFMutableDictionaryRef> q(item_query(service.get(), account.get()));
    Cf<CFDataRef> data(CFDataCreate(kCFAllocatorDefault, key.data(), CFIndex(key.size())));
    CFDictionarySetValue(q.get(), kSecAttrLabel, label.get());
    CFDictionarySetValue(q.get(), kSecValueData, data.get());
    const OSStatus status = SecItemAdd(q.get(), nullptr);
    if (status != errSecSuccess) {
        why = status == errSecDuplicateItem ? "an item is already there, and is not written over" : status_text(status);
        return false;
    }
    return true;
}

} // namespace nexus::app::vault
