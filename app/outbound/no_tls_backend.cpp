// nexus application: the TLS library behind outbound calls (outbound.h make_system_tls_backend).
//
// None is linked yet. v1.0.80 made its outbound HTTPS calls in a Python child (src/server/bsky_call.cpp,
// discord_call.cpp: urllib over Python's ssl module, ssl.create_default_context(): the system's OpenSSL and roots, with
// no say over the key exchange), and its mail in the same way (mail_call.cpp: imaplib and smtplib). v2's app/ links no
// TLS library (app/CMakeLists.txt: no Prax, no OpenSSL). A backend must offer only hybrid post-quantum groups, report
// the group it negotiated, and verify the chain against the system's roots; which library does that is roadmap row
// 1.11's open decision. Until then every outbound call fails here, by name.
#include "app/outbound/outbound.h"

namespace nexus::app::outbound {

std::unique_ptr<TlsBackend> make_system_tls_backend(std::string& why) {
    why = "no TLS library is linked into this build (roadmap row 1.11: the choice of a post-quantum TLS 1.3 library "
          "is open)";
    return nullptr;
}

}  // namespace nexus::app::outbound
