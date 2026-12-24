// nexus application: credentials for outbound calls, from the server's vault (outbound.h VaultSecretSource).
#include <mutex>

#include "app/outbound/outbound.h"
#include "nexus/vault/format.h"
#include "nexus/vault/vault.h"

namespace nexus::app::outbound {
namespace {

// One vault store is read by every job's worker; VaultStore is not safe to share between threads by itself.
std::mutex& vault_mutex() {
    static std::mutex mu;
    return mu;
}

}  // namespace

bool VaultSecretSource::lease(std::string_view seat, std::string_view name, vault::SecretBytes& out,
                              std::string& why) {
    out.clear();
    std::lock_guard<std::mutex> lock(vault_mutex());
    const vault::SeatRecord* rec = store_.find_seat(seat);
    if (rec == nullptr) {
        why = "no vault seat '" + std::string(seat) + "'";
        return false;
    }
    const std::string ai = rec->ai_name;
    vault::PqIdentity identity;
    if (const vault::Status s = store_.load_local_identity(seat, identity); !s.ok()) {
        why = s.message;
        return false;
    }
    if (const vault::Status s = store_.unwrap_secret(ai, seat, name, identity, out); !s.ok()) {
        out.clear();
        why = s.message;
        return false;
    }
    return true;
}

}  // namespace nexus::app::outbound
