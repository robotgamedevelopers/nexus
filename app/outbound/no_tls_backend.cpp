// nexus application: the TLS library behind outbound calls (outbound.h make_system_tls_backend).
//
// Built when no OpenSSL 3.5 or later was found at configure (the decided library, openssl_backend.cpp): every outbound
// call then fails by name. v1.0.80 made its calls in a Python child over Python's ssl module, with no say over the key
// exchange; v2 holds them to hybrid post-quantum TLS 1.3, which needs OpenSSL 3.5.
#include "app/outbound/outbound.h"

#if !defined(NEXUS_OUTBOUND_OPENSSL)

namespace nexus::app::outbound {

std::unique_ptr<TlsBackend> make_system_tls_backend(std::string& why) {
    why = "no TLS library is linked into this build (roadmap row 1.11: OpenSSL 3.5 or later was not found when it was "
          "configured)";
    return nullptr;
}

std::unique_ptr<TlsBackend> make_test_tls_backend(const std::string&, std::string& why) {
    return make_system_tls_backend(why);
}

}  // namespace nexus::app::outbound

#endif
