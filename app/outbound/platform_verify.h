// nexus application: the peer's certificate chain verified against macOS's own roots (roadmap row 1.11). OpenSSL makes
// the connection; on macOS its verify callback hands the chain here instead of judging it against OpenSSL's own root
// files, which macOS does not keep: SecTrust with SecPolicyCreateSSL for the host (platform_verify_apple.cpp). Linux
// keeps OpenSSL's own verification against the system's roots (SSL_CTX_set_default_verify_paths, SSL_set1_host).
//
// Certificates cross this seam as DER bytes only, so the platform file does not include OpenSSL. It runs only inside
// the handshake, on a job's worker, and makes no network call.
#pragma once

#include <string>
#include <vector>

namespace nexus::app::outbound {

using Der = std::vector<unsigned char>;

// Verifies `chain` (the leaf first, then what the server sent besides it) for the DNS name `host`. `extra_roots` are
// trusted besides the system's (the functional test's own CA; empty in production). True, or false with why.
// Defined only on macOS.
bool platform_verify_chain(const std::vector<Der>& chain, const std::string& host, const std::vector<Der>& extra_roots,
                           std::string& why);

}  // namespace nexus::app::outbound
