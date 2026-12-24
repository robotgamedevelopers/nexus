// Trace walk for models/VaultWrap.tla: drives the real VaultStore over a fake wrapping-key store (wrap_fake.h), with
// injected write failures for crashes, and records after every durable step the code's own state read back from
// disk and the store: the marker file, the key stored under the marker's id, each seat's key file (absent, plaintext,
// or wrapped under which key), a new key staged for a seat with its intent, how far the seat's vault file and the registry
// are given to it, whether the seat's identity is the one that was once in plaintext, and the open phase. A write fails
// before its file takes its place, or after (its directory's sync). VaultWrapTrace.tla checks each record is one VaultWrap step and
// that the model's state is the recorded one. --faulty-* mislabel one observation, so the check must fail.

#include "nexus/vault/format.h"
#include "nexus/vault/fs.h"
#include "nexus/vault/vault.h"
#include "nexus/vault/wrap.h"
#include "walk.h"
#include "wrap_fake.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace fs_std = std::filesystem;
using namespace nexus::app::vault;

namespace {

const char* const kSeats[3] = {"s1", "s2", "s3"};

std::string q(const std::string& s) { return "\"" + s + "\""; }

std::string read_all(const fs_std::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

struct Walk {
    fs_std::path root;
    std::shared_ptr<wrapfake::MemoryWrapKeyStore> store = std::make_shared<wrapfake::MemoryWrapKeyStore>();
    std::string phase = "closed";
    std::string first_id;       // "i1": the first marker id seen on disk
    std::map<std::string, std::string> plain_recipient;  // each seat's recipient while its key was in plaintext
    SecretBytes k1;             // "k1": the first key the code added to the store
    std::vector<std::string> records;
    std::string context;        // "wrap" inside load(), "create" inside create_seat_identity
    std::string last_renamed;   // the path of the durable write in flight
    int crash_countdown = 0;    // > 0: fail that many-th durable write of the vault from now
    bool fail_after = false;    // and fail it after its file has taken its place
    struct SeatState {
        std::string file, staged, resealed;
    };
    std::map<std::string, SeatState> last;  // each seat as last recorded
    bool crashed = false;
    std::string fault;          // --faulty-*
    bool fault_done = false;

    std::string marker_state(WrapMarker& m) const {
        if (!read_wrap_marker(root.string(), m).ok()) return "corrupt";
        switch (m.state) {
        case WrapMarker::State::absent: return "absent";
        case WrapMarker::State::pending: return "pending";
        case WrapMarker::State::active: return "active";
        }
        return "corrupt";
    }

    std::string key_name(const SecretBytes& k) const {
        if (k.empty()) return "none";
        if (!k1.empty() && k.size() == k1.size() && std::memcmp(k.data(), k1.data(), k.size()) == 0) return "k1";
        return "wrong";
    }

    std::string file_state(const std::string& seat, const std::string& id) const {
        const fs_std::path p = root / "keys" / (seat + ".nxkey");
        std::error_code ec;
        if (!fs_std::exists(p, ec)) return "absent";
        const std::string raw = read_all(p);
        const SecretBytes bytes(reinterpret_cast<const std::uint8_t*>(raw.data()), raw.size());
        if (!is_wrapped_seat_key(bytes)) return "plain";
        SecretBytes plain;
        if (!k1.empty() && open_seat_key(seat, id, k1, bytes, plain).ok()) return "k1";
        return "unopenable";
    }

    // The key a new seat key is staged under with its commit intent, while the key file is still the plaintext one.
    std::string staged_state(const std::string& seat, const std::string& id) const {
        std::error_code ec;
        if (!fs_std::exists(root / "intents" / (seat + ".intent"), ec) || file_state(seat, id) != "plain") return "none";
        if (!fs_std::exists(root / "keys" / (seat + ".nxkey.staged"), ec)) return "none";
        const std::string raw = read_all(root / "keys" / (seat + ".nxkey.staged"));
        const SecretBytes bytes(reinterpret_cast<const std::uint8_t*>(raw.data()), raw.size());
        SecretBytes plain;
        if (!k1.empty() && open_seat_key(seat, id, k1, bytes, plain).ok()) return "k1";
        return "unopenable";
    }

    // "sealed" once the seat's vault file is not sealed to the recipient it had in plaintext, "named" once the registry
    // does not name that recipient either.
    std::string resealed_state(const std::string& seat) const {
        const auto old = plain_recipient.find(seat);
        if (old == plain_recipient.end()) return "no";
        const std::string raw = read_all(root / "seats" / (seat + ".nv2"));
        std::string named;
        std::uint64_t generation = 0;
        std::vector<std::string> recipients;
        if (!inspect_vault_v2_header(std::vector<std::uint8_t>(raw.begin(), raw.end()), named, generation, recipients).ok()) {
            return "unreadable";
        }
        const bool sealed = std::find(recipients.begin(), recipients.end(), old->second) == recipients.end();
        const bool in_registry = read_all(root / "registry.nvmeta").find(old->second) != std::string::npos;
        if (!sealed) return in_registry ? "no" : "named before sealed";
        return in_registry ? "sealed" : "named";
    }

    // Whether the identity in the seat's key file is the one it had in plaintext before the first wrapped open.
    bool exposed(const std::string& seat, const std::string& id) const {
        const auto old = plain_recipient.find(seat);
        if (old == plain_recipient.end()) return false;
        const std::string raw = read_all(root / "keys" / (seat + ".nxkey"));
        SecretBytes bytes(reinterpret_cast<const std::uint8_t*>(raw.data()), raw.size());
        if (is_wrapped_seat_key(bytes)) {
            SecretBytes plain;
            if (k1.empty() || !open_seat_key(seat, id, k1, bytes, plain).ok()) return true;
            bytes = std::move(plain);
        }
        PqIdentity now;
        return !decode_private_identity(bytes.view_utf8(), now).ok() || now.pub.bech32 == old->second;
    }

    void record(const std::string& op, const std::string& seat = "none", const std::string& lease = "none") {
        WrapMarker m;
        const std::string marker = marker_state(m);
        if (first_id.empty() && !m.id.empty()) first_id = m.id;
        const std::string mid = m.id.empty() ? "none" : (m.id == first_id ? "i1" : "other");
        std::string check = "none";
        if (m.state == WrapMarker::State::active) check = (!k1.empty() && m.check == wrap_key_check(k1)) ? "k1" : "other";
        std::string store_key = "none";
        if (!m.id.empty()) {
            auto it = store->items.find(m.id);
            if (it != store->items.end()) store_key = key_name(it->second);
        }
        std::string files[3];
        // Seat keys are sealed under the vault's one id (i1). While the environment has taken the marker away the
        // files are still wrapped under it: read them back under first_id, not under the absent marker's empty id.
        const std::string& seal_id = m.id.empty() ? first_id : m.id;
        std::string stages[3];
        std::string reseals[3];
        std::string shown[3];
        for (int i = 0; i < 3; ++i) {
            files[i] = file_state(kSeats[i], seal_id);
            stages[i] = staged_state(kSeats[i], seal_id);
            reseals[i] = resealed_state(kSeats[i]);
            shown[i] = exposed(kSeats[i], seal_id) ? "TRUE" : "FALSE";
            last[kSeats[i]] = SeatState{files[i], stages[i], reseals[i]};
        }
        if (fault == "regenerate" && !fault_done && op == "refused" && store_key == "none") {
            check = "k2";
            fault_done = true;
        }
        if (fault == "plainafteropen" && !fault_done && op == "opened") {
            files[0] = "plain";
            fault_done = true;
        }
        if (fault == "sameidentity" && !fault_done && op == "wrap") {
            for (int i = 0; i < 3; ++i) {
                if (seat == kSeats[i]) shown[i] = "TRUE";
            }
            fault_done = true;
        }
        records.push_back("[op |-> " + q(op) + ", seat |-> " + q(seat) + ", lease |-> " + q(lease) + ", phase |-> " + q(phase) +
                          ", marker |-> " + q(marker) + ", mid |-> " + q(mid) + ", check |-> " + q(check) +
                          ", storeKey |-> " + q(store_key) + ", files |-> [s1 |-> " + q(files[0]) + ", s2 |-> " +
                          q(files[1]) + ", s3 |-> " + q(files[2]) + "], staged |-> [s1 |-> " + q(stages[0]) + ", s2 |-> " +
                          q(stages[1]) + ", s3 |-> " + q(stages[2]) + "], resealed |-> [s1 |-> " + q(reseals[0]) + ", s2 |-> " + q(reseals[1]) +
                          ", s3 |-> " + q(reseals[2]) + "], exposed |-> [s1 |-> " + shown[0] +
                          ", s2 |-> " + shown[1] + ", s3 |-> " + shown[2] + "]]");
    }

    // Records the step a durable write or a clean-up made, if any: the seats read back against what was last recorded.
    // (A write that puts the same state there again, as a finished rekey does, is no step.)
    void record_seat_steps() {
        WrapMarker m;
        (void)marker_state(m);
        const std::string seal_id = m.id.empty() ? first_id : m.id;
        for (const char* seat : kSeats) {
            const SeatState was = last[seat];
            const std::string resealed = resealed_state(seat);
            const std::string file = file_state(seat, seal_id);
            const std::string staged = staged_state(seat, seal_id);
            if (file != was.file) {
                record(context, seat);
            } else if (staged != was.staged) {
                record(staged == "none" ? "unstage" : "stage", seat);
            } else if (resealed != was.resealed) {
                record(resealed == "sealed" ? "seal" : "name", seat);
            }
        }
    }

    Status hook(fs::FsOp op, const std::string& path) {
        if (op == fs::FsOp::rename_temp) {
            last_renamed = path;
            if (crash_countdown > 0 && --crash_countdown == 0) {
                crashed = true;
                if (!fail_after) {
                    last_renamed.clear();
                    return Status::fail(ErrorCode::io_error, "walk: simulated crash");
                }
            }
            return Status::success();
        }
        if (op == fs::FsOp::sync_dir && !last_renamed.empty()) {
            // The rename has landed: this step is on disk.
            const std::string path_done = last_renamed;
            last_renamed.clear();
            if (path_done.find("wrap.nvmeta") != std::string::npos) {
                WrapMarker m;
                record(marker_state(m) == "pending" ? "pending" : "active");
            } else {
                record_seat_steps();
            }
            if (crashed && fail_after) {
                fail_after = false;
                return Status::fail(ErrorCode::io_error, "walk: simulated failed directory sync");
            }
        }
        return Status::success();
    }
};

} // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    if (!args.faulty.empty() && args.faulty != "regenerate" && args.faulty != "plainafteropen" &&
        args.faulty != "sameidentity") {
        std::fprintf(stderr, "unknown fault kind: %s\n", args.faulty.c_str());
        return 2;
    }

    Walk w;
    w.fault = args.faulty;
    w.root = fs_std::current_path() / "vault-wrap-walk" / "vault";
    std::error_code ec;
    fs_std::remove_all(w.root.parent_path(), ec);

    // Before this row: two seats whose keys are plaintext.
    {
        VaultStore bare(w.root.string());
        PqIdentity a, b;
        if (!bare.load().ok() || !bare.create_seat_identity("s1", "s1", Owner("quill"), a, true, false).ok() ||
            !bare.create_seat_identity("s2", "s2", Owner("quill"), b, false, false).ok()) {
            std::fprintf(stderr, "walk: setup failed\n");
            return 1;
        }
        w.plain_recipient = {{"s1", a.pub.bech32}, {"s2", b.pub.bech32}};
    }
    w.store->on_add = [&](const std::string& id) {
        if (w.k1.empty()) w.k1 = w.store->items.at(id);
        w.record("add");
    };
    fs::set_fault_hook_for_test([&](fs::FsOp op, const std::string& path) { return w.hook(op, path); });
    w.record("start");

    std::unique_ptr<VaultStore> open;
    walk::Random rnd(args.seed);
    bool s3_made = false;
    bool ever_opened = false;
    std::string saved_marker; // a marker file the environment took away
    int failures = 0;

    auto begin = [&]() {
        w.phase = "opening";
        w.record("begin");
        w.context = "wrap";
        w.crashed = false;
        // Crashes are most telling in the first wrapped open (the migration), which a walk has once: nine tries in ten
        // there, so that it is stopped several times on its way, and one in three after.
        const bool crash = ever_opened ? rnd.below(3) == 0 : rnd.below(10) != 0;
        w.crash_countdown = crash ? static_cast<int>(1 + rnd.below(7)) : 0;
        w.fail_after = crash && rnd.below(2) == 0;
        auto v = std::make_unique<VaultStore>(w.root.string(), w.store);
        const Status s = v->load();
        w.crash_countdown = 0;
        w.fail_after = false;
        w.record_seat_steps();  // a failed write's clean-up
        if (s.ok()) {
            ever_opened = true;
            w.phase = "open";
            w.record("opened");
            open = std::move(v);
        } else if (w.crashed) {
            w.phase = "closed";
            w.record("close");
        } else if (s.code == ErrorCode::missing_key || s.code == ErrorCode::registry_drift ||
                   s.code == ErrorCode::tampered_or_corrupt) {
            w.phase = "refused";
            w.record("refused");
        } else {
            std::fprintf(stderr, "walk: load failed unexpectedly: %s\n", s.format().c_str());
            ++failures;
        }
    };

    WrapMarker m;
    // Until the trace holds `steps` steps after its start (each pass below adds at least one record, or none when its
    // pick does not apply, so the bound on passes only stops a walk that cannot move).
    const std::size_t want = static_cast<std::size_t>(args.steps) + 1;
    for (int pass = 0; w.records.size() < want && failures == 0 && pass < args.steps * 50; ++pass) {
        const bool active = w.marker_state(m) == "active";
        const unsigned pick = rnd.below(14);
        // A lease beside whatever the server's store is doing: it must write nothing (the fault hook would record a
        // step of its own, and the state read back must be as it was).
        if (pick >= 12) {
            VaultStore lease(w.root.string(), w.store);
            const Status s = lease.load(/*recover=*/false);
            if (!s.ok() && s.code != ErrorCode::missing_key && s.code != ErrorCode::registry_drift) {
                std::fprintf(stderr, "walk: a lease failed unexpectedly: %s\n", s.format().c_str());
                ++failures;
                continue;
            }
            w.record("lease", "none", !s.ok() ? "refused" : lease.wraps_seat_keys() ? "wrapped" : "plain");
            continue;
        }
        // The environment takes the marker file away while the server is down, or puts it back.
        if (pick == 10 && active && w.phase == "closed" && ever_opened) {  // seat keys are wrapped by then
            saved_marker = read_all(wrap_marker_path(w.root.string()));
            fs_std::remove(wrap_marker_path(w.root.string()), ec);
            w.record("losemarker");
            continue;
        }
        if (pick == 11 && !saved_marker.empty() && w.marker_state(m) == "absent" &&
            (w.phase == "closed" || w.phase == "refused")) {
            std::ofstream out(wrap_marker_path(w.root.string()), std::ios::binary | std::ios::trunc);
            out << saved_marker;
            out.close();
            saved_marker.clear();
            w.record("restoremarker");
            continue;
        }
        // The regenerate fault needs a refusal for a missing key: lose the key once, early.
        const bool force_lose = w.fault == "regenerate" && !w.fault_done && active &&
                                w.store->items.count(m.id) != 0 && w.phase != "opening";
        if (force_lose || (pick == 0 && active && w.store->items.count(m.id) != 0)) {
            w.store->items.erase(m.id);
            w.record("lose");
        } else if (pick == 1 && active) {
            auto it = w.store->items.find(m.id);
            if (it != w.store->items.end() && w.key_name(it->second) == "wrong") continue;
            SecretBytes other;
            if (!new_wrap_key(other).ok()) return 1;
            w.store->items[m.id] = other;
            w.record("wrong");
        } else if (pick <= 3 && active && !w.k1.empty()) {
            auto it = w.store->items.find(m.id);
            if (it != w.store->items.end() && w.key_name(it->second) == "k1") continue;
            w.store->items[m.id] = w.k1;
            w.record("restore");
        } else if (w.phase == "closed" || w.phase == "refused") {
            begin();
        } else if (w.phase == "open" && !s3_made && pick <= 6) {
            w.context = "create";
            PqIdentity c;
            const Status cs = open->create_seat_identity("s3", "s3", Owner("quill"), c, false, false);
            if (!cs.ok()) {
                std::fprintf(stderr, "walk: create failed: %s\n", cs.format().c_str());
                ++failures;
            }
            s3_made = true;
        } else if (w.phase == "open") {
            open.reset();
            w.phase = "closed";
            w.record("close");
        }
    }

    fs::set_fault_hook_for_test({});
    open.reset();
    fs_std::remove_all(w.root.parent_path(), ec);
    if (failures != 0) return 1;
    if (!w.fault.empty() && !w.fault_done) {
        std::fprintf(stderr, "walk: fault %s was never injected\n", w.fault.c_str());
        return 1;
    }
    return walk::write(args.out, "VaultWrapTraceData", w.records) ? 0 : 1;
}
