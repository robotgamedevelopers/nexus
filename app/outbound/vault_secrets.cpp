// nexus application: credentials for outbound calls, from the server's vault (outbound.h VaultSecretSource).
#include "app/outbound/outbound.h"
#include "nexus/vault/format.h"
#include "nexus/vault/vault.h"

namespace nexus::app::outbound {

bool VaultSecretSource::lease(std::string_view seat, std::string_view name, vault::SecretBytes& out,
                              std::string& why) {
    out.clear();
    vault::VaultStore store(root_, wrap_store_, mas_owner_);
    if (const vault::Status s = store.load(/*recover=*/false); !s.ok()) {
        why = s.message;
        return false;
    }
    if (seat.empty() || store.find_seat(seat) == nullptr) {
        why = "no vault seat '" + std::string(seat) + "'";
        return false;
    }
    vault::PqIdentity identity;
    if (const vault::Status s = store.load_local_identity(seat, identity); !s.ok()) {
        why = s.message;
        return false;
    }
    // The caller is the AI the connection names (Credential::seat; the engine gives each AI the seat of its own name),
    // never the name the registry holds: a seat recorded as another AI's is refused, not opened as that AI.
    if (const vault::Status s = store.unwrap_secret(/*caller_ai=*/seat, seat, name, identity, out); !s.ok()) {
        out.clear();
        why = s.message;
        return false;
    }
    return true;
}

}  // namespace nexus::app::outbound
