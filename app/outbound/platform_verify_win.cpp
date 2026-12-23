// nexus application: the peer's chain verified by CryptoAPI against Windows's own roots (platform_verify.h):
// CertGetCertificateChain builds the chain from the leaf with what the server sent besides it, then
// CertVerifyCertificateChainPolicy (CERT_CHAIN_POLICY_SSL) checks it leads to a trusted root and names the host.
#include "app/outbound/platform_verify.h"

#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincrypt.h>

namespace nexus::app::outbound {
namespace {

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(n > 0 ? n : 0), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &out[0], n);
    return out;
}

std::string hex(DWORD v) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "0x%08lx", static_cast<unsigned long>(v));
    return buf;
}

// A store in memory holding `ders`; null when one is not a certificate.
HCERTSTORE memory_store(const std::vector<Der>& ders) {
    HCERTSTORE store = CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, CERT_STORE_CREATE_NEW_FLAG, nullptr);
    if (store == nullptr) return nullptr;
    for (const Der& der : ders) {
        if (!CertAddEncodedCertificateToStore(store, X509_ASN_ENCODING, der.data(), static_cast<DWORD>(der.size()),
                                              CERT_STORE_ADD_ALWAYS, nullptr)) {
            CertCloseStore(store, 0);
            return nullptr;
        }
    }
    return store;
}

struct Owned {
    HCERTSTORE extra = nullptr, roots = nullptr;
    HCERTCHAINENGINE engine = nullptr;
    PCCERT_CONTEXT leaf = nullptr;
    PCCERT_CHAIN_CONTEXT chain = nullptr;
    ~Owned() {
        if (chain != nullptr) CertFreeCertificateChain(chain);
        if (leaf != nullptr) CertFreeCertificateContext(leaf);
        if (engine != nullptr) CertFreeCertificateChainEngine(engine);
        if (roots != nullptr) CertCloseStore(roots, 0);
        if (extra != nullptr) CertCloseStore(extra, 0);
    }
};

}  // namespace

bool platform_verify_chain(const std::vector<Der>& chain, const std::string& host, const std::vector<Der>& extra_roots,
                           std::string& why) {
    if (chain.empty()) {
        why = "the server sent no certificate";
        return false;
    }
    Owned o;
    o.leaf = CertCreateCertificateContext(X509_ASN_ENCODING, chain[0].data(), static_cast<DWORD>(chain[0].size()));
    o.extra = memory_store(std::vector<Der>(chain.begin() + 1, chain.end()));
    if (o.leaf == nullptr || o.extra == nullptr) {
        why = "the server's certificate is not one Windows can read";
        return false;
    }
    HCERTCHAINENGINE engine = HCCE_CURRENT_USER;  // the user's and the machine's trusted roots
    if (!extra_roots.empty()) {
        // The extra roots trusted besides the system's: an engine whose exclusive roots are these, tried after the
        // system's engine refuses (the functional test's own CA only).
        o.roots = memory_store(extra_roots);
        if (o.roots == nullptr) {
            why = "the extra root is not one Windows can read";
            return false;
        }
    }
    LPSTR usage[] = {const_cast<LPSTR>(szOID_PKIX_KP_SERVER_AUTH)};
    CERT_CHAIN_PARA para{};
    para.cbSize = sizeof para;
    para.RequestedUsage.dwType = USAGE_MATCH_TYPE_AND;
    para.RequestedUsage.Usage.cUsageIdentifier = 1;
    para.RequestedUsage.Usage.rgpszUsageIdentifier = usage;
    const std::wstring name = widen(host);

    auto check = [&](HCERTCHAINENGINE e, std::string& reason) -> bool {
        if (o.chain != nullptr) {
            CertFreeCertificateChain(o.chain);
            o.chain = nullptr;
        }
        if (!CertGetCertificateChain(e, o.leaf, nullptr, o.extra, &para, CERT_CHAIN_REVOCATION_CHECK_CHAIN_EXCLUDE_ROOT,
                                     nullptr, &o.chain)) {
            reason = "CertGetCertificateChain failed: " + hex(GetLastError());
            return false;
        }
        SSL_EXTRA_CERT_CHAIN_POLICY_PARA ssl{};
        ssl.cbSize = sizeof ssl;
        ssl.dwAuthType = AUTHTYPE_SERVER;
        ssl.pwszServerName = const_cast<wchar_t*>(name.c_str());
        // A revocation server the machine cannot reach is not a refusal (v1's Python checked no revocation at all).
        ssl.fdwChecks = SECURITY_FLAG_IGNORE_REVOCATION;
        CERT_CHAIN_POLICY_PARA policy{};
        policy.cbSize = sizeof policy;
        policy.pvExtraPolicyPara = &ssl;
        CERT_CHAIN_POLICY_STATUS status{};
        status.cbSize = sizeof status;
        if (!CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL, o.chain, &policy, &status)) {
            reason = "CertVerifyCertificateChainPolicy failed: " + hex(GetLastError());
            return false;
        }
        if (status.dwError != 0) {
            switch (static_cast<DWORD>(status.dwError)) {
                case static_cast<DWORD>(CERT_E_UNTRUSTEDROOT):
                    reason = "Windows does not trust the server's certificate's root";
                    break;
                case static_cast<DWORD>(CERT_E_CN_NO_MATCH):
                    reason = "the server's certificate is not for " + host;
                    break;
                case static_cast<DWORD>(CERT_E_EXPIRED):
                    reason = "the server's certificate has expired or is not yet valid";
                    break;
                default:
                    reason = "Windows refused the server's certificate: " + hex(static_cast<DWORD>(status.dwError));
            }
            return false;
        }
        return true;
    };

    if (check(engine, why)) return true;
    if (o.roots == nullptr) return false;
    CERT_CHAIN_ENGINE_CONFIG config{};
    config.cbSize = sizeof config;
    config.hExclusiveRoot = o.roots;
    if (!CertCreateCertificateChainEngine(&config, &o.engine)) {
        why = "CertCreateCertificateChainEngine failed: " + hex(GetLastError());
        return false;
    }
    std::string second;
    if (check(o.engine, second)) {
        why.clear();
        return true;
    }
    why = second;
    return false;
}

}  // namespace nexus::app::outbound

#endif  // _WIN32
