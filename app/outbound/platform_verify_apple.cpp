// nexus application: the peer's chain verified by SecTrust against macOS's own roots (platform_verify.h).
#include "app/outbound/platform_verify.h"

#if defined(__APPLE__)

#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>

namespace nexus::app::outbound {
namespace {

// Owns one CoreFoundation reference.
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
    T* out() { return &ref_; }

private:
    T ref_;
};

std::string cf_text(CFStringRef s) {
    if (s == nullptr) return {};
    const CFIndex len = CFStringGetLength(s);
    const CFIndex max = CFStringGetMaximumSizeForEncoding(len, kCFStringEncodingUTF8) + 1;
    std::string out(static_cast<std::size_t>(max), '\0');
    if (!CFStringGetCString(s, &out[0], max, kCFStringEncodingUTF8)) return {};
    out.resize(std::char_traits<char>::length(out.c_str()));
    return out;
}

// An array of SecCertificateRef from DER, or null when one is not a certificate.
CFMutableArrayRef certificates(const std::vector<Der>& ders) {
    CFMutableArrayRef array = CFArrayCreateMutable(kCFAllocatorDefault, 0, &kCFTypeArrayCallBacks);
    if (array == nullptr) return nullptr;
    for (const Der& der : ders) {
        Cf<CFDataRef> data(CFDataCreate(kCFAllocatorDefault, der.data(), static_cast<CFIndex>(der.size())));
        Cf<SecCertificateRef> cert(data.get() != nullptr ? SecCertificateCreateWithData(kCFAllocatorDefault, data.get())
                                                         : nullptr);
        if (cert.get() == nullptr) {
            CFRelease(array);
            return nullptr;
        }
        CFArrayAppendValue(array, cert.get());
    }
    return array;
}

}  // namespace

bool platform_verify_chain(const std::vector<Der>& chain, const std::string& host, const std::vector<Der>& extra_roots,
                           std::string& why) {
    if (chain.empty()) {
        why = "the server sent no certificate";
        return false;
    }
    Cf<CFMutableArrayRef> certs(certificates(chain));
    if (certs.get() == nullptr) {
        why = "the server's certificate is not one macOS can read";
        return false;
    }
    Cf<CFStringRef> name(CFStringCreateWithBytes(kCFAllocatorDefault, reinterpret_cast<const UInt8*>(host.data()),
                                                 static_cast<CFIndex>(host.size()), kCFStringEncodingUTF8, false));
    // An SSL server policy for the host: the chain must lead to a trusted root and name the host.
    Cf<SecPolicyRef> policy(SecPolicyCreateSSL(true, name.get()));
    Cf<SecTrustRef> trust;
    if (policy.get() == nullptr ||
        SecTrustCreateWithCertificates(certs.get(), policy.get(), trust.out()) != errSecSuccess) {
        why = "SecTrust could not be made for the chain";
        return false;
    }
    // The chain is judged from what the server sent and the system holds: no fetch of a missing intermediate or of a
    // revocation answer, which no deadline or cancel of the call could end (v1's Python made none either).
    if (SecTrustSetNetworkFetchAllowed(trust.get(), false) != errSecSuccess) {
        why = "SecTrust could not be kept off the network";
        return false;
    }
    if (!extra_roots.empty()) {
        Cf<CFMutableArrayRef> anchors(certificates(extra_roots));
        // The extra roots besides the system's, never in their place.
        if (anchors.get() == nullptr || SecTrustSetAnchorCertificates(trust.get(), anchors.get()) != errSecSuccess ||
            SecTrustSetAnchorCertificatesOnly(trust.get(), false) != errSecSuccess) {
            why = "the extra root is not one macOS can read";
            return false;
        }
    }
    Cf<CFErrorRef> error;
    if (SecTrustEvaluateWithError(trust.get(), error.out())) return true;
    Cf<CFStringRef> text(error.get() != nullptr ? CFErrorCopyDescription(error.get()) : nullptr);
    why = cf_text(text.get());
    if (why.empty()) why = "macOS does not trust the server's certificate for " + host;
    return false;
}

}  // namespace nexus::app::outbound

#endif  // __APPLE__
