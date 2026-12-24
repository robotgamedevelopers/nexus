// nexus application: the peer's certificate chain verified against the platform's own roots (roadmap row 1.11, the
// decided library's macOS and Windows half). OpenSSL makes the connection; on macOS and Windows its verify callback
// hands the chain here instead of judging it against OpenSSL's own root files, which those systems do not keep:
//   macOS    SecTrust with SecPolicyCreateSSL for the host (platform_verify_apple.cpp)
//   Windows  CertGetCertificateChain, then CertVerifyCertificateChainPolicy with CERT_CHAIN_POLICY_SSL for the host
//            (platform_verify_win.cpp)
// Linux keeps OpenSSL's own verification against the system's roots (SSL_CTX_set_default_verify_paths, SSL_set1_host).
//
// Certificates cross this seam as DER bytes only, so neither platform file includes OpenSSL. It blocks (SecTrust may
// fetch an intermediate the server left out); it runs only inside the handshake, on a job's worker.
#pragma once

#include <cstdio>
#include <string>
#include <vector>

namespace nexus::app::outbound {

using Der = std::vector<unsigned char>;

// Verifies `chain` (the leaf first, then what the server sent besides it) for the DNS name `host`. `extra_roots` are
// trusted besides the platform's (the functional test's own CA; empty in production). True, or false with why.
// Defined only on macOS and Windows.
bool platform_verify_chain(const std::vector<Der>& chain, const std::string& host, const std::vector<Der>& extra_roots,
                           std::string& why);

}  // namespace nexus::app::outbound
