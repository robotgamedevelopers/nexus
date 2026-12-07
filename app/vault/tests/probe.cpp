#include "nexus/vault/compat.h"
#include "nexus/vault/crypto.h"
#include "nexus/vault/format.h"
#include "nexus/vault/fs.h"
#include "nexus/vault/redactor.h"
#include "nexus/vault/vault.h"

int main() {
    using namespace nexus::app::vault;
    PqIdentity id;
    Status s = generate_pq_identity(id);
    if (!s.ok()) return 1;
    Redactor red;
    red.add_secret_view("TOK", "sk-ant-probe-secret-12345");
    if (red.scrub("sk-ant-probe-secret-12345").find("probe-secret") != std::string::npos) return 2;
    std::map<std::string, SecretBytes> dummy;
    (void)compat::parse_legacy_kv_bundle("A=1", dummy);
    return 0;
}
