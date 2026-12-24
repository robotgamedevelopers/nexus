// The macOS login keychain as the store of the vault's wrapping keys (nexus/vault/wrap_platform.h says why the
// keychain). Not unit tested: that would reach the person's keychain. The open pass over it is, with a fake store
// (tests/vault_wrap_test.cpp); tests/vault_keychain_functional_test.cpp reaches the real keychain and is labelled
// functional.

#include "nexus/vault/wrap_platform.h"

#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>

#include <mutex>
#include <string>

// The legacy keychain calls below (SecKeychainOpen, SecKeychainGetStatus,
// SecKeychainSetUserInteractionAllowed, kSecMatchSearchList, kSecUseKeychain) and
// kSecUseAuthenticationUIFail are marked deprecated by macOS, but they are what pins one keychain file and turns
// every dialog off for a program that is not entitled to the data-protection keychain (wrap_platform.h says why
// both matter). Their warnings are silenced in this file only.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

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

// The item: a generic password by service and account (a file keychain never synchronizes). No dialog, ever.
CFMutableDictionaryRef item_query(CFStringRef service, CFStringRef account) {
    CFMutableDictionaryRef q = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks,
                                                         &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(q, kSecClass, kSecClassGenericPassword);
    CFDictionarySetValue(q, kSecAttrService, service);
    CFDictionarySetValue(q, kSecAttrAccount, account);
    CFDictionarySetValue(q, kSecUseAuthenticationUI, kSecUseAuthenticationUIFail);
    return q;
}

// No dialog of any kind while one of these is held: a file keychain asks for its password and for an item's access
// list through securityd, which kSecUseAuthenticationUIFail is not documented to stop; this switch, for the whole
// process, is. The earlier setting comes back at the end of the scope.
// One at a time: the switch is the whole process's, and a mail call's worker reads the wrapping key beside others
// (app/outbound/vault_secrets.cpp), so one that ended would turn the dialogs back on under another.
std::mutex& dialog_mutex() {
    static std::mutex mu;
    return mu;
}

class NoKeychainDialog {
public:
    NoKeychainDialog() : one_at_a_time_(dialog_mutex()) {
        Boolean was = true;
        if (SecKeychainGetUserInteractionAllowed(&was) == errSecSuccess) was_ = was;
        off_ = SecKeychainSetUserInteractionAllowed(false) == errSecSuccess;
    }
    ~NoKeychainDialog() {
        if (off_) (void)SecKeychainSetUserInteractionAllowed(was_);
    }
    NoKeychainDialog(const NoKeychainDialog&) = delete;
    NoKeychainDialog& operator=(const NoKeychainDialog&) = delete;
    bool off() const { return off_; }

private:
    std::lock_guard<std::mutex> one_at_a_time_;
    Boolean was_ = true;
    bool off_ = false;
};

constexpr const char* kDialogsStayOn = "the keychain's dialogs could not be turned off, so it is not asked";

// The pinned keychain file, opened and checked: present, readable and unlocked. Never the session's search list.
bool open_pinned(const std::string& path, SecKeychainRef* out, std::string& why) {
    *out = nullptr;
    OSStatus status = SecKeychainOpen(path.c_str(), out);
    if (status != errSecSuccess || *out == nullptr) {
        why = "cannot open the keychain " + path + ": " + status_text(status);
        return false;
    }
    SecKeychainStatus state = 0;
    status = SecKeychainGetStatus(*out, &state);
    if (status != errSecSuccess) {
        why = "the keychain " + path + " is not usable: " + status_text(status);
        CFRelease(*out);
        *out = nullptr;
        return false;
    }
    if ((state & kSecUnlockStateStatus) == 0) {
        why = "the keychain " + path + " is locked (it is never unlocked by a dialog here)";
        CFRelease(*out);
        *out = nullptr;
        return false;
    }
    return true;
}

} // namespace

std::string KeychainWrapKeyStore::where(std::string_view id) const {
    return "the keychain " + keychain_path_ + " (service " + service_ + ", account " + std::string(id) + ")";
}

WrapRead KeychainWrapKeyStore::read(std::string_view id, SecretBytes& key_out, std::string& why) {
    key_out.clear();
    const NoKeychainDialog quiet;
    if (!quiet.off()) {
        why = kDialogsStayOn;
        return WrapRead::failed;
    }
    SecKeychainRef kc_ref = nullptr;
    if (!open_pinned(keychain_path_, &kc_ref, why)) return WrapRead::failed;
    Cf<SecKeychainRef> kc(kc_ref);
    const void* kcs[1] = {kc.get()};
    Cf<CFArrayRef> search(CFArrayCreate(kCFAllocatorDefault, kcs, 1, &kCFTypeArrayCallBacks));
    Cf<CFStringRef> service(cf_string(service_));
    Cf<CFStringRef> account(cf_string(id));
    Cf<CFMutableDictionaryRef> q(item_query(service.get(), account.get()));
    CFDictionarySetValue(q.get(), kSecMatchSearchList, search.get());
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
    const NoKeychainDialog quiet;
    if (!quiet.off()) {
        why = kDialogsStayOn;
        return false;
    }
    SecKeychainRef kc_ref = nullptr;
    if (!open_pinned(keychain_path_, &kc_ref, why)) return false;
    Cf<SecKeychainRef> kc(kc_ref);
    Cf<CFStringRef> service(cf_string(service_));
    Cf<CFStringRef> account(cf_string(id));
    Cf<CFStringRef> label(cf_string("nexus vault wrapping key"));
    Cf<CFMutableDictionaryRef> q(item_query(service.get(), account.get()));
    // No copy of the key in a CFData of its own: the bytes stay in the wiped SecretBytes (kCFAllocatorNull).
    Cf<CFDataRef> data(CFDataCreateWithBytesNoCopy(kCFAllocatorDefault, key.data(), CFIndex(key.size()),
                                                   kCFAllocatorNull));
    CFDictionarySetValue(q.get(), kSecUseKeychain, kc.get());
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

#pragma clang diagnostic pop
