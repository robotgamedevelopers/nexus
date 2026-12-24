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
    const vault::SeatRecord* rec = store.find_seat(seat);
    if (rec == nullptr) {
        why = "no vault seat '" + std::string(seat) + "'";
        return false;
    }
    // The seat is the connection's AI's own, named after it. One that holds another AI's record is refused: unwrapping as
    // whoever the record names would check nothing.
    const std::string ai(seat);
    if (rec->ai_name != ai) {
        why = "the vault seat '" + ai + "' is not that AI's own";
        return false;
    }
    vault::PqIdentity identity;
    if (const vault::Status s = store.load_local_identity(seat, identity); !s.ok()) {
        why = s.message;
        return false;
    }
    if (const vault::Status s = store.unwrap_secret(ai, seat, name, identity, out); !s.ok()) {
        out.clear();
        why = s.message;
        return false;
    }
    return true;
}

}  // namespace nexus::app::outbound
