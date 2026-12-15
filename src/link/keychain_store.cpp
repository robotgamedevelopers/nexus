#include "link/keychain_store.h"

#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>

#include <string>

namespace nexus::link {

const char kDeviceKeyService[] = "com.robotgamedevelopers.nexus.device-ssh-key";
const char kDeviceKeyAccount[] = "ssh-key";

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

CFStringRef cfString(const std::string& s) {
    return CFStringCreateWithBytes(kCFAllocatorDefault, reinterpret_cast<const UInt8*>(s.data()), CFIndex(s.size()),
        kCFStringEncodingUTF8, false);
}

std::string statusText(OSStatus status) {
    std::string text = "OSStatus " + std::to_string(int(status));
    Cf<CFStringRef> message(SecCopyErrorMessageString(status, nullptr));
    if (message.get() != nullptr) {
        char buffer[256] = "";
        if (CFStringGetCString(message.get(), buffer, sizeof buffer, kCFStringEncodingUTF8))
            text += std::string(" (") + buffer + ")";
    }
    return text;
}

// The item's identity: a generic password by service and account, this device's only (never synchronizable).
CFMutableDictionaryRef itemQuery(CFStringRef service, CFStringRef account) {
    CFMutableDictionaryRef q = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks,
        &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(q, kSecClass, kSecClassGenericPassword);
    CFDictionarySetValue(q, kSecAttrService, service);
    CFDictionarySetValue(q, kSecAttrAccount, account);
    CFDictionarySetValue(q, kSecAttrSynchronizable, kCFBooleanFalse);
    return q;
}

} // namespace

Stored KeychainStore::read(std::string* value, std::string* why) {
    Cf<CFStringRef> service(cfString(service_));
    Cf<CFStringRef> account(cfString(account_));
    Cf<CFMutableDictionaryRef> q(itemQuery(service.get(), account.get()));
    CFDictionarySetValue(q.get(), kSecReturnData, kCFBooleanTrue);
    CFDictionarySetValue(q.get(), kSecMatchLimit, kSecMatchLimitOne);
    CFTypeRef found = nullptr;
    const OSStatus status = SecItemCopyMatching(q.get(), &found);
    Cf<CFTypeRef> data(found);
    if (status == errSecItemNotFound) return Stored::Missing;
    if (status != errSecSuccess) {
        *why = statusText(status);
        return Stored::Failed;
    }
    if (found == nullptr || CFGetTypeID(found) != CFDataGetTypeID()) {
        *why = "the Keychain's item has no data";
        return Stored::Failed;
    }
    const auto bytes = static_cast<CFDataRef>(found);
    value->assign(reinterpret_cast<const char*>(CFDataGetBytePtr(bytes)), std::size_t(CFDataGetLength(bytes)));
    return Stored::Found;
}

bool KeychainStore::add(const std::string& value, std::string* why) {
    Cf<CFStringRef> service(cfString(service_));
    Cf<CFStringRef> account(cfString(account_));
    Cf<CFMutableDictionaryRef> q(itemQuery(service.get(), account.get()));
    Cf<CFDataRef> data(CFDataCreate(kCFAllocatorDefault, reinterpret_cast<const UInt8*>(value.data()),
        CFIndex(value.size())));
    CFDictionarySetValue(q.get(), kSecAttrAccessible, kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly);
    CFDictionarySetValue(q.get(), kSecValueData, data.get());
    const OSStatus status = SecItemAdd(q.get(), nullptr);
    if (status != errSecSuccess) {
        *why = status == errSecDuplicateItem ? "an item is already there, and is not written over" : statusText(status);
        return false;
    }
    return true;
}

} // namespace nexus::link
