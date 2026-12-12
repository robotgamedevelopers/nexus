// Audit round 2 probe (vault slice): crash mid-rekey, then a staged file that cannot be read at the next load.
// Step 1: rekey a seat with update_local_key, and fail the final key rename (the crash point after the seat file and
// registry already name the new key). Step 2: make the staged new key unreadable (a transient read error), load again.
// Expected (fail closed): load refuses and keeps the staged key. Observed before the fix: the staged key is deleted.
#include "nexus/vault/fs.h"
#include "nexus/vault/vault.h"

#include <cstdio>
#include <filesystem>
#include <sys/stat.h>

using namespace nexus::app::vault;
namespace fsx = std::filesystem;

int main(int argc, char** argv) {
    const std::string root = argc > 1 ? argv[1] : "/tmp/audit-r2-vault/rekey-root";
    std::error_code ec;
    fsx::remove_all(root, ec);
    PqIdentity id, nid;
    {
        VaultStore vs(root);
        if (!vs.load().ok() || !vs.create_seat_identity("s1", "ai1", Owner::glenn, id).ok()) return 2;
        if (!vs.accept_secret("s1", "TOKEN", SecretBytes(std::string_view("synthetic-probe-value-123")), id).ok()) return 2;
        (void)generate_pq_identity(nid);
        const std::string key_path = root + "/keys/s1.nxkey";
        fs::set_fault_hook_for_test([&](fs::FsOp op, const std::string& path) {
            if (op == fs::FsOp::rename_temp && path == key_path) return Status::fail(ErrorCode::io_error, "crash");
            return Status::success();
        });
        Status rs = vs.rekey_seat("s1", id, nid.pub.bech32, true, &nid);
        fs::set_fault_hook_for_test(nullptr);
        std::printf("rekey (crash at key rename): %s\n", rs.ok() ? "ok" : error_name(rs.code));
    }
    const std::string staged = root + "/keys/s1.nxkey.staged";
    std::printf("staged new key present after crash: %s\n", fsx::exists(staged) ? "yes" : "no");
    ::chmod(staged.c_str(), 0000);  // transient read failure stand-in
    {
        VaultStore vs(root);
        Status ls = vs.load();
        std::printf("load with unreadable staged key: %s\n", ls.ok() ? "ok" : error_name(ls.code));
    }
    const bool kept = fsx::exists(staged);
    std::printf("staged new key present after load: %s\n", kept ? "yes" : "NO (only copy of the new seat key deleted)");
    if (kept) ::chmod(staged.c_str(), 0600);
    {
        VaultStore vs(root);
        Status ls = vs.load();
        PqIdentity disk;
        Status ks = vs.load_local_identity("s1", disk);
        SecretBytes v;
        Status us = ks.ok() ? vs.unwrap_secret("ai1", "s1", "TOKEN", disk, v) : ks;
        std::printf("after restore: load=%s seat-open=%s\n", ls.ok() ? "ok" : error_name(ls.code),
                    us.ok() ? "ok" : error_name(us.code));
        SecretBytes w;
        Status os = vs.unwrap_secret("ai1", "s1", "TOKEN", id, w);
        std::printf("old key opens seat: %s\n", os.ok() ? "yes" : "no");
    }
    return kept ? 0 : 1;
}
