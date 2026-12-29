// Seat keys wrapped under a key held outside the state directory (roadmap t-sp-later-vault): unit tests.
// A fake wrapping-key store in memory (wrap_fake.h) stands for the keychain; no test reaches a real keychain, the
// network, or a file outside its own working directory.

#include "nexus/vault/crypto.h"
#include "nexus/vault/format.h"
#include "nexus/vault/fs.h"
#include "nexus/vault/vault.h"
#include "nexus/vault/wrap.h"
#include "nexus/vault/wrap_platform.h"
#include "check.h"
#include "../../../core/tests/cases.h"
#include "wrap_fake.h"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <stdlib.h>
#include <sys/stat.h>
#endif

using namespace nexus::app::vault;
namespace fs_std = std::filesystem;
using wrapfake::MemoryWrapKeyStore;

namespace {

// A fresh directory inside this test's working directory (ctest runs each test in its own).
fs_std::path fresh_dir(const std::string& name) {
    const fs_std::path p = fs_std::current_path() / ("wrap-" + name);
    std::error_code ec;
    fs_std::remove_all(p, ec);
    fs_std::create_directories(p, ec);
    return p;
}

std::string read_bytes(const fs_std::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

bool contains(const std::string& hay, const std::string& needle) { return hay.find(needle) != std::string::npos; }

bool is_wrapped_file(const fs_std::path& p) { return read_bytes(p).rfind(std::string(kWrappedSeatKeyMagic), 0) == 0; }

bool identity_equal(const PqIdentity& a, const PqIdentity& b) {
    return a.pub.bech32 == b.pub.bech32 && a.seed.size() == b.seed.size() &&
           std::memcmp(a.seed.data(), b.seed.data(), a.seed.size()) == 0;
}

// Two seats made by a vault opened without a wrapping-key store: the state a vault is in before this row.
void make_unwrapped_vault(const std::string& root, PqIdentity& a, PqIdentity& b) {
    VaultStore v(root);
    CHECK_OK(v.load());
    CHECK_OK(v.create_seat_identity("alpha", "alpha", Owner("quill"), a, true, false));
    CHECK_OK(v.create_seat_identity("bravo", "bravo", Owner("quill"), b, false, false));
    CHECK_OK(v.accept_secret("bravo", "API_TOKEN", SecretBytes("wrap-test-secret-value-0001"), b));
}

// A new vault opened with a store: the marker goes active, the key is stored once, and new seat keys are written
// only wrapped and read back as the same identity.
void test_fresh_vault_writes_only_wrapped_keys() {
    const fs_std::path dir = fresh_dir("fresh");
    const std::string root = (dir / "vault").string();
    auto store = std::make_shared<MemoryWrapKeyStore>();
    PqIdentity made;
    {
        VaultStore v(root, store);
        CHECK_OK(v.load());
        CHECK(v.wraps_seat_keys());
        CHECK(store->items.size() == 1);
        WrapMarker m;
        CHECK_OK(read_wrap_marker(root, m));
        CHECK(m.state == WrapMarker::State::active);
        CHECK(store->items.count(m.id) == 1);
        CHECK(m.check == wrap_key_check(store->items.at(m.id)));
        CHECK_OK(v.create_seat_identity("alpha", "alpha", Owner("quill"), made, true, false));
        const std::string file = read_bytes(dir / "vault" / "keys" / "alpha.nxkey");
        CHECK(is_wrapped_file(dir / "vault" / "keys" / "alpha.nxkey"));
        // Nothing of the plaintext key file is on disk: not its header, not its recipient.
        CHECK(!contains(file, "pq_recipient"));
        CHECK(!contains(file, made.pub.bech32));
        PqIdentity back;
        CHECK_OK(v.load_local_identity("alpha", back));
        CHECK(identity_equal(back, made));
    }
    // A second open finds the key and adds none.
    VaultStore again(root, store);
    CHECK_OK(again.load());
    CHECK(store->adds == 1);
    PqIdentity back;
    CHECK_OK(again.load_local_identity("alpha", back));
    CHECK(identity_equal(back, made));
}

// The identity a seat has now: a wrapped open gives each seat that had a plaintext key a new one.
PqIdentity identity_now(const std::string& root, std::shared_ptr<WrapKeyStore> store, const char* seat) {
    VaultStore v(root, std::move(store));
    PqIdentity id;
    CHECK_OK(v.load());
    CHECK_OK(v.load_local_identity(seat, id));
    return id;
}

// An existing vault (plaintext seat keys) is migrated at its first wrapped open: every key file wrapped, a new
// identity for each seat, the seat's secrets and minted keys still there, and no plaintext left in the key files. The
// plaintext key of a backup made before opens nothing the vault holds from then on.
void test_first_open_migrates_plaintext_keys() {
    const fs_std::path dir = fresh_dir("migrate");
    const std::string root = (dir / "vault").string();
    PqIdentity a, b;
    make_unwrapped_vault(root, a, b);
    const std::string plain_a = read_bytes(dir / "vault" / "keys" / "alpha.nxkey");
    CHECK(contains(plain_a, "pq_recipient"));
    std::string minted;
    {
        VaultStore before(root);
        CHECK_OK(before.load());
        CHECK_OK(before.mint_identity_keys("bravo", b));
        minted = before.public_keys("bravo").at(0).public_line;
    }

    auto store = std::make_shared<MemoryWrapKeyStore>();
    VaultStore v(root, store);
    CHECK_OK(v.load());
    for (const char* seat : {"alpha", "bravo"}) {
        const fs_std::path p = dir / "vault" / "keys" / (std::string(seat) + ".nxkey");
        CHECK(is_wrapped_file(p));
        CHECK(!contains(read_bytes(p), "pq_recipient"));
    }
    PqIdentity ra, rb;
    CHECK_OK(v.load_local_identity("alpha", ra));
    CHECK_OK(v.load_local_identity("bravo", rb));
    CHECK(!identity_equal(ra, a) && ra.pub.bech32 != a.pub.bech32);
    CHECK(!identity_equal(rb, b) && rb.pub.bech32 != b.pub.bech32);
    SecretBytes got;
    CHECK_OK(v.unwrap_secret("bravo", "bravo", "API_TOKEN", rb, got));
    CHECK(got.view_utf8() == "wrap-test-secret-value-0001");
    CHECK(v.public_keys("bravo").size() == 1 && v.public_keys("bravo")[0].public_line == minted);
    // A secret stored after the migration, and the old key against the seat's file itself.
    CHECK_OK(v.accept_secret("bravo", "LATER", SecretBytes("wrap-test-secret-value-0003"), rb));
    const std::string sealed_now = read_bytes(dir / "vault" / "seats" / "bravo.nv2");
    const std::vector<std::uint8_t> blob(sealed_now.begin(), sealed_now.end());
    VaultPayload payload;
    CHECK(!open_vault_v2(blob, "bravo", b, payload).ok());
    CHECK_OK(open_vault_v2(blob, "bravo", rb, payload));
    CHECK(!fs_std::exists(dir / "vault" / "intents" / "bravo.intent"));
    CHECK(!fs_std::exists(dir / "vault" / "keys" / "bravo.nxkey.staged"));
    // The migration is in the audit, by seat.
    int wrapped = 0;
    for (const auto& ev : v.audit_log()) wrapped += ev.action == "wrap_seat_key" ? 1 : 0;
    CHECK(wrapped == 2);
    // Once only: the next open keeps the identities.
    CHECK(identity_equal(identity_now(root, store, "bravo"), rb));
}

// A plaintext key that is not its seat's (put back from a backup made before the migration): wrapped as it is, refused
// when used, and it takes nothing with it: the seat's file and the registry stay as they were.
void test_old_plaintext_key_put_back_opens_nothing() {
    const fs_std::path dir = fresh_dir("putback");
    const std::string root = (dir / "vault").string();
    PqIdentity a, b;
    make_unwrapped_vault(root, a, b);
    const fs_std::path key_b = dir / "vault" / "keys" / "bravo.nxkey";
    const std::string old_key = read_bytes(key_b);
    auto store = std::make_shared<MemoryWrapKeyStore>();
    const PqIdentity now = identity_now(root, store, "bravo");
    const std::string good_key = read_bytes(key_b);
    const std::string sealed = read_bytes(dir / "vault" / "seats" / "bravo.nv2");
    const std::string registry = read_bytes(dir / "vault" / "registry.nvmeta");
    {
        std::ofstream out(key_b, std::ios::binary | std::ios::trunc);
        out << old_key;
    }
    VaultStore v(root, store);
    CHECK_OK(v.load());
    CHECK(is_wrapped_file(key_b));
    PqIdentity got;
    CHECK_REFUSED(v.load_local_identity("bravo", got), ErrorCode::registry_drift);
    CHECK_OK(v.load_local_identity("alpha", got));
    CHECK(read_bytes(dir / "vault" / "seats" / "bravo.nv2") == sealed);
    CHECK(read_bytes(dir / "vault" / "registry.nvmeta") == registry);
    {
        std::ofstream out(key_b, std::ios::binary | std::ios::trunc);
        out << good_key;
    }
    CHECK(identity_equal(identity_now(root, store, "bravo"), now));
}

// The wrapping key missing from its store: the open is refused, saying where and what to do, and nothing changes:
// no new key is made, the marker and every key file stay byte for byte.
void test_missing_wrapping_key_is_refused_never_regenerated() {
    const fs_std::path dir = fresh_dir("missing");
    const std::string root = (dir / "vault").string();
    PqIdentity a, b;
    make_unwrapped_vault(root, a, b);
    auto store = std::make_shared<MemoryWrapKeyStore>();
    {
        VaultStore v(root, store);
        CHECK_OK(v.load());
        CHECK_OK(v.load_local_identity("alpha", a));
    }
    const std::string marker_before = read_bytes(wrap_marker_path(root));
    const std::string key_before = read_bytes(dir / "vault" / "keys" / "alpha.nxkey");

    auto empty = std::make_shared<MemoryWrapKeyStore>();
    VaultStore v(root, empty);
    const Status s = v.load();
    CHECK_REFUSED(s, ErrorCode::missing_key);
    CHECK(contains(s.message, "the test store"));
    CHECK(contains(s.message, "no new key is made"));
    CHECK(contains(s.fix, "recovery key"));
    CHECK(empty->adds == 0);
    CHECK(empty->items.empty());
    CHECK(!v.wraps_seat_keys());
    CHECK(read_bytes(wrap_marker_path(root)) == marker_before);
    CHECK(read_bytes(dir / "vault" / "keys" / "alpha.nxkey") == key_before);
    // Nor does a later seat key go to disk in plaintext through the refused store.
    PqIdentity c;
    CHECK_REFUSED(v.create_seat_identity("charlie", "charlie", Owner("quill"), c), ErrorCode::missing_key);
    CHECK(!fs_std::exists(dir / "vault" / "keys" / "charlie.nxkey"));

    // Put back, the same vault opens with the same identities.
    VaultStore restored(root, store);
    CHECK_OK(restored.load());
    PqIdentity ra;
    CHECK_OK(restored.load_local_identity("alpha", ra));
    CHECK(identity_equal(ra, a));
}

// The marker lost while seat keys are wrapped (a partial restore): refused, no new id or key, nothing written; a
// pending marker over wrapped keys is refused the same way; the marker put back opens the same identities.
void test_lost_marker_over_wrapped_keys_is_refused() {
    const fs_std::path dir = fresh_dir("lostmarker");
    const std::string root = (dir / "vault").string();
    PqIdentity a, b;
    make_unwrapped_vault(root, a, b);
    auto store = std::make_shared<MemoryWrapKeyStore>();
    {
        VaultStore v(root, store);
        CHECK_OK(v.load());
        CHECK_OK(v.load_local_identity("alpha", a));
    }
    const std::string marker = read_bytes(wrap_marker_path(root));
    WrapMarker m;
    CHECK_OK(read_wrap_marker(root, m));
    fs_std::remove(wrap_marker_path(root));
    {
        VaultStore v(root, store);
        const Status s = v.load();
        CHECK_REFUSED(s, ErrorCode::tampered_or_corrupt);
        CHECK(contains(s.message, "wrap.nvmeta"));
        CHECK(contains(s.fix, "restore"));
    }
    CHECK(!fs_std::exists(wrap_marker_path(root)));
    CHECK(store->items.size() == 1 && store->adds == 1);
    CHECK_OK(write_wrap_marker(root, WrapMarker{WrapMarker::State::pending, m.id, {}}));
    {
        VaultStore v(root, store);
        CHECK_REFUSED(v.load(), ErrorCode::tampered_or_corrupt);
    }
    CHECK(store->adds == 1);
    {
        std::ofstream out(wrap_marker_path(root), std::ios::binary | std::ios::trunc);
        out << marker;
    }
    VaultStore back(root, store);
    CHECK_OK(back.load());
    PqIdentity ra;
    CHECK_OK(back.load_local_identity("alpha", ra));
    CHECK(identity_equal(ra, a));
}

// A wrong key under the vault's id, or a store that cannot be read: refused, nothing written.
void test_wrong_key_and_unreadable_store_are_refused() {
    const fs_std::path dir = fresh_dir("wrong");
    const std::string root = (dir / "vault").string();
    PqIdentity a, b;
    make_unwrapped_vault(root, a, b);
    auto store = std::make_shared<MemoryWrapKeyStore>();
    {
        VaultStore v(root, store);
        CHECK_OK(v.load());
    }
    WrapMarker m;
    CHECK_OK(read_wrap_marker(root, m));
    const std::string key_before = read_bytes(dir / "vault" / "keys" / "alpha.nxkey");

    auto wrong = std::make_shared<MemoryWrapKeyStore>();
    SecretBytes other;
    CHECK_OK(new_wrap_key(other));
    wrong->items.emplace(m.id, other);
    VaultStore w(root, wrong);
    CHECK_REFUSED(w.load(), ErrorCode::registry_drift);
    CHECK(wrong->adds == 0);
    CHECK(read_bytes(dir / "vault" / "keys" / "alpha.nxkey") == key_before);

    store->fail_reads = true;
    VaultStore u(root, store);
    const Status s = u.load();
    CHECK_REFUSED(s, ErrorCode::io_error);
    CHECK(contains(s.fix, "nothing in the vault was changed"));
    CHECK(store->adds == 1);
    CHECK(read_bytes(dir / "vault" / "keys" / "alpha.nxkey") == key_before);
    store->fail_reads = false;

    // A store that cannot be read on a NEW vault is never taken for an empty one: no key is added.
    const std::string root2 = (dir / "vault2").string();
    auto failing = std::make_shared<MemoryWrapKeyStore>();
    failing->fail_reads = true;
    VaultStore n(root2, failing);
    CHECK_REFUSED(n.load(), ErrorCode::io_error);
    CHECK(failing->adds == 0);
}

// A vault opened without a store, on keys that are wrapped: a wrapped key is refused (never handed out as garbage),
// and no plaintext seat key is written into it.
void test_unwrapped_open_of_wrapped_vault_refuses() {
    const fs_std::path dir = fresh_dir("nostore");
    const std::string root = (dir / "vault").string();
    PqIdentity a, b;
    make_unwrapped_vault(root, a, b);
    auto store = std::make_shared<MemoryWrapKeyStore>();
    {
        VaultStore v(root, store);
        CHECK_OK(v.load());
    }
    VaultStore bare(root);
    CHECK_OK(bare.load());
    CHECK(!bare.wraps_seat_keys());
    PqIdentity got;
    const Status s = bare.load_local_identity("alpha", got);
    CHECK_REFUSED(s, ErrorCode::missing_key);
    CHECK(contains(s.message, "wrapped"));
    PqIdentity c;
    CHECK_REFUSED(bare.create_seat_identity("charlie", "charlie", Owner("quill"), c), ErrorCode::missing_key);
    CHECK(!fs_std::exists(dir / "vault" / "keys" / "charlie.nxkey"));
    // A plaintext key file put into a wrapped vault behind the server's back is refused while the vault is open.
    VaultStore open(root, store);
    CHECK_OK(open.load());
    {
        VaultStore plain_writer((dir / "other").string());
        CHECK_OK(plain_writer.load());
        PqIdentity d;
        CHECK_OK(plain_writer.create_seat_identity("alpha", "alpha", Owner("quill"), d, true, false));
        fs_std::copy_file(dir / "other" / "keys" / "alpha.nxkey", dir / "vault" / "keys" / "alpha.nxkey",
                          fs_std::copy_options::overwrite_existing);
    }
    CHECK_REFUSED(open.load_local_identity("alpha", got), ErrorCode::registry_drift);
}

// A wrapped seat key is bound to its seat: one seat's file under another seat's name does not open.
void test_wrapped_key_is_bound_to_its_seat() {
    const fs_std::path dir = fresh_dir("bound");
    const std::string root = (dir / "vault").string();
    auto store = std::make_shared<MemoryWrapKeyStore>();
    VaultStore v(root, store);
    CHECK_OK(v.load());
    PqIdentity a, b;
    CHECK_OK(v.create_seat_identity("alpha", "alpha", Owner("quill"), a, true, false));
    CHECK_OK(v.create_seat_identity("bravo", "bravo", Owner("quill"), b, false, false));
    fs_std::copy_file(dir / "vault" / "keys" / "alpha.nxkey", dir / "vault" / "keys" / "bravo.nxkey",
                      fs_std::copy_options::overwrite_existing);
    PqIdentity got;
    CHECK_REFUSED(v.load_local_identity("bravo", got), ErrorCode::tampered_or_corrupt);

    // And to its byte: one flipped byte of the sealed key is refused.
    SecretBytes plain;
    std::vector<std::uint8_t> sealed;
    WrapMarker m;
    CHECK_OK(read_wrap_marker(root, m));
    CHECK_OK(seal_seat_key("alpha", m.id, store->items.at(m.id), "a seat key file", sealed));
    SecretBytes bytes(sealed.data(), sealed.size());
    CHECK_OK(open_seat_key("alpha", m.id, store->items.at(m.id), bytes, plain));
    CHECK(plain.view_utf8() == "a seat key file");
    bytes.data()[bytes.size() - 1] = static_cast<std::uint8_t>(bytes.data()[bytes.size() - 1] ^ 0x01u);
    CHECK_REFUSED(open_seat_key("alpha", m.id, store->items.at(m.id), bytes, plain), ErrorCode::tampered_or_corrupt);
    // Under another id: named as the wrong wrapping key, not as corruption.
    std::string other_id;
    CHECK_OK(new_wrap_id(other_id));
    CHECK_REFUSED(open_seat_key("alpha", other_id, store->items.at(m.id), SecretBytes(sealed.data(), sealed.size()),
                                plain),
                  ErrorCode::registry_drift);
}

// Each durable write of the first wrapped open failing, before its file takes its place or after (the directory's sync
// fails): the next open finishes the pass, one key is stored, every seat has a new identity, and its secrets open
// with it.
void test_failure_at_each_step_resumes() {
    constexpr int kWrites = 14;
    for (int fault = 0; fault < 2 * kWrites; ++fault) {
        const int crash_at = fault % kWrites + 1;
        const bool after_rename = fault >= kWrites;
        const fs_std::path dir = fresh_dir("crash" + std::to_string(fault));
        const std::string root = (dir / "vault").string();
        PqIdentity a, b;
        make_unwrapped_vault(root, a, b);
        auto store = std::make_shared<MemoryWrapKeyStore>();
        // Durable writes of the pass, in order: pending marker (1), active marker (2), then for alpha (3 to 8) and
        // bravo (9 to 14) the staged seat file, the staged key, the intent, the seat file, the registry and the key.
        int writes = 0;
        bool fail_sync = false;
        fs::set_fault_hook_for_test([&](fs::FsOp op, const std::string& path) -> Status {
            const bool ours = path.find("wrap.nvmeta") != std::string::npos ||
                              path.find("registry.nvmeta") != std::string::npos ||
                              path.find("/keys/") != std::string::npos ||
                              path.find("/seats/") != std::string::npos ||
                              path.find("/intents/") != std::string::npos;
            if (op == fs::FsOp::rename_temp && ours && ++writes == crash_at) {
                fail_sync = after_rename;
                if (!after_rename) return Status::fail(ErrorCode::io_error, "simulated crash");
            }
            if (op == fs::FsOp::sync_dir && fail_sync) {
                fail_sync = false;
                return Status::fail(ErrorCode::io_error, "simulated failed directory sync");
            }
            return Status::success();
        });
        {
            VaultStore v(root, store);
            CHECK_REFUSED(v.load(), ErrorCode::io_error);
        }
        fs::set_fault_hook_for_test({});
        CHECK(writes == crash_at);
        VaultStore v(root, store);
        CHECK_OK(v.load());
        CHECK(store->items.size() == 1);
        CHECK(is_wrapped_file(dir / "vault" / "keys" / "alpha.nxkey"));
        CHECK(is_wrapped_file(dir / "vault" / "keys" / "bravo.nxkey"));
        PqIdentity ra, rb;
        CHECK_OK(v.load_local_identity("alpha", ra));
        CHECK_OK(v.load_local_identity("bravo", rb));
        CHECK(!identity_equal(ra, a));
        CHECK(!identity_equal(rb, b));
        SecretBytes got;
        CHECK_OK(v.unwrap_secret("bravo", "bravo", "API_TOKEN", rb, got));
        CHECK(got.view_utf8() == "wrap-test-secret-value-0001");
        for (const char* sub : {"keys", "seats", "intents"}) {
            for (const auto& e : fs_std::directory_iterator(dir / "vault" / sub)) {
                CHECK(e.path().extension() != ".staged" && e.path().extension() != ".intent");
            }
        }
    }
    // The store's add failing (the keychain refusing) leaves the marker pending and no key; the next open adds one.
    const fs_std::path dir = fresh_dir("addfail");
    const std::string root = (dir / "vault").string();
    auto store = std::make_shared<MemoryWrapKeyStore>();
    store->fail_adds = true;
    {
        VaultStore v(root, store);
        CHECK_REFUSED(v.load(), ErrorCode::io_error);
    }
    WrapMarker m;
    CHECK_OK(read_wrap_marker(root, m));
    CHECK(m.state == WrapMarker::State::pending);
    store->fail_adds = false;
    VaultStore v(root, store);
    CHECK_OK(v.load());
    CHECK(store->items.size() == 1);
    CHECK(store->items.count(m.id) == 1);
}

// The migration stopped with a seat's file already sealed to its new key, and the staged key cannot be read at the next
// open: that open is refused and deletes nothing; once it can be read, the seat's secrets are there.
void test_staged_key_that_cannot_be_read_is_kept() {
    for (const char* which : {"keys/bravo.nxkey.staged", "seats/bravo.nv2.staged"}) {
        const fs_std::path dir = fresh_dir("staged");
        const std::string root = (dir / "vault").string();
        PqIdentity a, b;
        make_unwrapped_vault(root, a, b);
        auto store = std::make_shared<MemoryWrapKeyStore>();
        fs::set_fault_hook_for_test([](fs::FsOp op, const std::string& path) -> Status {
            if (op == fs::FsOp::rename_temp && path.size() > 11 &&
                path.compare(path.size() - 11, 11, "bravo.nxkey") == 0) {
                return Status::fail(ErrorCode::io_error, "simulated crash");
            }
            return Status::success();
        });
        {
            VaultStore v(root, store);
            CHECK_REFUSED(v.load(), ErrorCode::io_error);
        }
        fs::set_fault_hook_for_test({});
        // A directory in its place cannot be read as a file, by any user.
        const fs_std::path staged = dir / "vault" / which;
        const fs_std::path aside = dir / "aside";
        CHECK(fs_std::exists(staged));
        fs_std::rename(staged, aside);
        fs_std::create_directory(staged);
        {
            VaultStore v(root, store);
            CHECK_REFUSED(v.load(), ErrorCode::io_error);
        }
        CHECK(fs_std::exists(dir / "vault" / "intents" / "bravo.intent"));
        CHECK(fs_std::exists(dir / "vault" / "keys" / "bravo.nxkey.staged"));
        fs_std::remove(staged);
        fs_std::rename(aside, staged);
        VaultStore v(root, store);
        CHECK_OK(v.load());
        PqIdentity rb;
        SecretBytes got;
        CHECK_OK(v.load_local_identity("bravo", rb));
        CHECK(!identity_equal(rb, b));
        CHECK_OK(v.unwrap_secret("bravo", "bravo", "API_TOKEN", rb, got));
        CHECK(got.view_utf8() == "wrap-test-secret-value-0001");
    }
}

// A seat whose vault file does not open at the first wrapped open (set aside here, as a restore may leave it) is
// unusable, and its old key is not wrapped and forgotten: once the file is back, the next open gives it a new identity.
void test_seat_file_that_does_not_open_waits() {
    const fs_std::path dir = fresh_dir("waits");
    const std::string root = (dir / "vault").string();
    PqIdentity a, b;
    make_unwrapped_vault(root, a, b);
    const fs_std::path seat_file = dir / "vault" / "seats" / "bravo.nv2";
    const fs_std::path key = dir / "vault" / "keys" / "bravo.nxkey";
    fs_std::rename(seat_file, dir / "aside.nv2");
    auto store = std::make_shared<MemoryWrapKeyStore>();
    {
        VaultStore v(root, store);
        CHECK_OK(v.load());
        CHECK(v.is_seat_unusable("bravo") && !v.is_seat_unusable("alpha"));
        CHECK(!is_wrapped_file(key) && is_wrapped_file(dir / "vault" / "keys" / "alpha.nxkey"));
        PqIdentity got;
        CHECK_REFUSED(v.load_local_identity("bravo", got), ErrorCode::tampered_or_corrupt);
    }
    fs_std::rename(dir / "aside.nv2", seat_file);
    VaultStore v(root, store);
    CHECK_OK(v.load());
    CHECK(!v.is_seat_unusable("bravo") && is_wrapped_file(key));
    PqIdentity rb;
    SecretBytes got;
    CHECK_OK(v.load_local_identity("bravo", rb));
    CHECK(!identity_equal(rb, b));
    CHECK_OK(v.unwrap_secret("bravo", "bravo", "API_TOKEN", rb, got));
    CHECK(got.view_utf8() == "wrap-test-secret-value-0001");
}

// Rekeying a seat with a new local key writes that key wrapped, and a recovery rekey across a reopen keeps working.
void test_rekey_writes_wrapped_key() {
    const fs_std::path dir = fresh_dir("rekey");
    const std::string root = (dir / "vault").string();
    auto store = std::make_shared<MemoryWrapKeyStore>();
    VaultStore v(root, store);
    CHECK_OK(v.load());
    PqIdentity a;
    CHECK_OK(v.create_seat_identity("alpha", "alpha", Owner("quill"), a, true, false));
    CHECK_OK(v.accept_secret("alpha", "API_TOKEN", SecretBytes("wrap-test-secret-value-0002"), a));
    PqIdentity fresh;
    CHECK_OK(generate_pq_identity(fresh));
    CHECK_OK(v.rekey_seat("alpha", a, fresh.pub.bech32, true, &fresh));
    CHECK(is_wrapped_file(dir / "vault" / "keys" / "alpha.nxkey"));
    CHECK(!fs_std::exists(dir / "vault" / "keys" / "alpha.nxkey.staged"));
    VaultStore again(root, store);
    CHECK_OK(again.load());
    PqIdentity back;
    CHECK_OK(again.load_local_identity("alpha", back));
    CHECK(identity_equal(back, fresh));
    SecretBytes got;
    CHECK_OK(again.unwrap_secret("alpha", "alpha", "API_TOKEN", back, got));
    CHECK(got.view_utf8() == "wrap-test-secret-value-0002");
}

// The marker file: written and read back, and a malformed one refused, never taken for absent.
void test_marker_round_trip_and_malformed() {
    const fs_std::path dir = fresh_dir("marker");
    const std::string root = dir.string();
    WrapMarker m;
    CHECK_OK(read_wrap_marker(root, m));
    CHECK(m.state == WrapMarker::State::absent);
    std::string id;
    CHECK_OK(new_wrap_id(id));
    CHECK_OK(write_wrap_marker(root, WrapMarker{WrapMarker::State::pending, id, {}}));
    CHECK_OK(read_wrap_marker(root, m));
    CHECK(m.state == WrapMarker::State::pending && m.id == id && m.check.empty());
    SecretBytes key;
    CHECK_OK(new_wrap_key(key));
    CHECK_OK(write_wrap_marker(root, WrapMarker{WrapMarker::State::active, id, wrap_key_check(key)}));
    CHECK_OK(read_wrap_marker(root, m));
    CHECK(m.state == WrapMarker::State::active && m.check == wrap_key_check(key));
    // The check value is not the key.
    CHECK(!contains(read_bytes(wrap_marker_path(root)), crypto::hex_encode(key.data(), key.size())));
    {
        std::ofstream out(wrap_marker_path(root), std::ios::binary | std::ios::trunc);
        out << "# nexus-vault-wrap-v1\nSTATE\tactive\nID\t" << id << "\n";
    }
    CHECK_REFUSED(read_wrap_marker(root, m), ErrorCode::tampered_or_corrupt);
    CHECK_REFUSED(write_wrap_marker(root, WrapMarker{WrapMarker::State::active, "../x", "00"}),
                  ErrorCode::invalid_argument);
}

// The file store: a key added and read back, never written over, kept 0600 in a 0700 directory, a malformed id
// refused (no path outside its directory), and a missing item said as missing.
void test_file_store() {
    const fs_std::path dir = fresh_dir("filestore");
    FileWrapKeyStore fs_store((dir / "wrap").string());
    std::string id;
    CHECK_OK(new_wrap_id(id));
    SecretBytes key, got;
    std::string why;
    CHECK(fs_store.read(id, got, why) == WrapRead::missing);
    CHECK_OK(new_wrap_key(key));
    CHECK(fs_store.add(id, key, why));
    CHECK(fs_store.read(id, got, why) == WrapRead::found);
    CHECK(got.size() == key.size() && std::memcmp(got.data(), key.data(), key.size()) == 0);
    SecretBytes other;
    CHECK_OK(new_wrap_key(other));
    CHECK(!fs_store.add(id, other, why));
    CHECK(contains(why, "not written over"));
    CHECK(fs_store.read(id, got, why) == WrapRead::found);
    CHECK(std::memcmp(got.data(), key.data(), key.size()) == 0);
    CHECK(fs_store.read("../../etc/passwd", got, why) == WrapRead::failed);
    CHECK(!fs_store.add("../escape", key, why));
#if !defined(_WIN32)
    struct stat st {};
    CHECK(::stat(fs_store.where(id).c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);
    CHECK(::stat(fs_store.dir().c_str(), &st) == 0 && (st.st_mode & 0777) == 0700);
    // A key file others can read is refused as a failure, never used, never taken for missing.
    CHECK(::chmod(fs_store.where(id).c_str(), 0644) == 0);
    CHECK(fs_store.read(id, got, why) == WrapRead::failed);
#endif
    // Never written over even when the file appears between any check and the write (another writer racing):
    // the hook plants a file at the final name just before the key is put in place; add refuses, and the planted
    // bytes stay as they were, with no temporary file left behind.
    {
        std::string id2;
        CHECK_OK(new_wrap_id(id2));
        const std::string target = fs_store.where(id2);
        fs::set_fault_hook_for_test([&](fs::FsOp op, const std::string& path) -> Status {
            if (op == fs::FsOp::rename_temp && path == target) {
                std::ofstream planted(target, std::ios::binary);
                planted << "planted";
            }
            return Status::success();
        });
        CHECK(!fs_store.add(id2, key, why));
        fs::set_fault_hook_for_test({});
        CHECK(contains(why, "not written over"));
        CHECK(read_bytes(target) == "planted");
        int leftovers = 0;
        for (const auto& entry : fs_std::directory_iterator(fs_store.dir())) {
            leftovers += entry.path().filename().string().find(".new") != std::string::npos ? 1 : 0;
        }
        CHECK(leftovers == 0);
    }
    // And the whole pass over a file store beside the vault.
    auto file_store = std::make_shared<FileWrapKeyStore>((dir / "state-vault-wrap").string());
    VaultStore v((dir / "state" / "vault").string(), file_store);
    CHECK_OK(v.load());
    PqIdentity a, back;
    CHECK_OK(v.create_seat_identity("alpha", "alpha", Owner("quill"), a, true, false));
    VaultStore again((dir / "state" / "vault").string(), file_store);
    CHECK_OK(again.load());
    CHECK_OK(again.load_local_identity("alpha", back));
    CHECK(identity_equal(back, a));
}

// An absolute path of this system: Windows' has a drive.
std::string at(const char* path) {
#if defined(_WIN32)
    return std::string("C:") + path;
#else
    return path;
#endif
}

bool same_dir(const std::string& got, const std::string& want) { return fs_std::path(got) == fs_std::path(want); }

// Where the key is kept: a file beside the state dir by default on every platform, macOS included; the keychain only
// when NEXUS_VAULT_WRAP=keychain asks for it; NEXUS_VAULT_WRAP_DIR names the file store's directory; never inside
// the state dir.
void test_resolve_wrap_location() {
    WrapLocation loc;
    // The default is the file beside the state dir, on macOS as elsewhere: never the keychain by itself.
    CHECK_OK(resolve_wrap_location(at("/home/ada/.nexus"), "", "", true, loc));
    CHECK(loc.kind == WrapLocation::Kind::file && same_dir(loc.dir, at("/home/ada/.nexus-vault-wrap")));
    CHECK_OK(resolve_wrap_location(at("/home/ada/.nexus/"), "", "file", false, loc));
    CHECK(loc.kind == WrapLocation::Kind::file && same_dir(loc.dir, at("/home/ada/.nexus-vault-wrap")));
    CHECK_OK(resolve_wrap_location(at("/work/t1/home/.nexus"), "", "", true, loc));
    CHECK(loc.kind == WrapLocation::Kind::file && same_dir(loc.dir, at("/work/t1/home/.nexus-vault-wrap")));
    // The keychain only when asked for, only on macOS, and never together with a directory.
    CHECK_OK(resolve_wrap_location(at("/home/ada/.nexus"), "", "keychain", true, loc));
    CHECK(loc.kind == WrapLocation::Kind::keychain);
    CHECK_REFUSED(resolve_wrap_location(at("/home/ada/.nexus"), "", "keychain", false, loc), ErrorCode::invalid_argument);
    CHECK_REFUSED(resolve_wrap_location(at("/home/ada/.nexus"), at("/keys/nexus"), "keychain", true, loc),
                  ErrorCode::invalid_argument);
    CHECK_REFUSED(resolve_wrap_location(at("/home/ada/.nexus"), "", "tpm", true, loc), ErrorCode::invalid_argument);
    // NEXUS_VAULT_WRAP_DIR names the file store's directory.
    CHECK_OK(resolve_wrap_location(at("/home/ada/.nexus"), at("/keys/nexus"), "", true, loc));
    CHECK(loc.kind == WrapLocation::Kind::file && same_dir(loc.dir, at("/keys/nexus")));
    // Never inside the state dir, nor holding it; never relative.
    CHECK_REFUSED(resolve_wrap_location(at("/home/ada/.nexus"), at("/home/ada/.nexus/wrap"), "", false, loc),
                  ErrorCode::invalid_argument);
    CHECK_REFUSED(resolve_wrap_location(at("/home/ada/.nexus"), at("/home/ada/.nexus"), "", false, loc),
                  ErrorCode::invalid_argument);
    CHECK_REFUSED(resolve_wrap_location(at("/home/ada/.nexus"), at("/home/ada/.nexus/../.nexus/x"), "", false, loc),
                  ErrorCode::invalid_argument);
    CHECK_REFUSED(resolve_wrap_location(at("/home/ada/.nexus"), at("/home"), "", false, loc), ErrorCode::invalid_argument);
    CHECK_REFUSED(resolve_wrap_location(at("/home/ada/.nexus"), "wrap", "", false, loc), ErrorCode::invalid_argument);
    CHECK_REFUSED(resolve_wrap_location("relative/state", "", "", false, loc), ErrorCode::invalid_argument);
    CHECK_REFUSED(resolve_wrap_location("/", "", "", false, loc), ErrorCode::invalid_argument);
    // Never where every walled program may read; a name that only begins like a system root is not under it.
    for (const char* open_dir : {"/etc/nexus/wrap", "/usr/local/nexus", "/lib64/x", "/dev/shm/nexus", "/etc"}) {
        CHECK_REFUSED(resolve_wrap_location(at("/home/ada/.nexus"), open_dir, "", false, loc), ErrorCode::invalid_argument);
    }
    CHECK_OK(resolve_wrap_location(at("/home/ada/.nexus"), at("/etcetera/keys"), "", false, loc));
    for (const char* open_dir : {"/opt/homebrew/var/nexus-wrap", "/opt/local/x", "/Library/Developer/x", "/private/etc/x"}) {
        CHECK_REFUSED(resolve_wrap_location("/Users/ada/.nexus", open_dir, "", true, loc), ErrorCode::invalid_argument);
        CHECK_OK(resolve_wrap_location(at("/home/ada/.nexus"), at(open_dir), "", false, loc));
    }
}

#if !defined(_WIN32)
// A try that stopped between adding the key and syncing its name, or its directory's: the next open syncs both before
// the marker goes active, and wraps no seat key while either fails.
void test_key_is_durable_before_the_marker_names_it() {
    const fs_std::path dir = fresh_dir("settle");
    const std::string root = (dir / "vault").string();
    const std::string keys = (dir / "keys").string();
    auto store = std::make_shared<FileWrapKeyStore>(keys);
    PqIdentity a, b;
    make_unwrapped_vault(root, a, b);
    // The marker is pending and its key is already there.
    WrapMarker m;
    CHECK_OK(new_wrap_id(m.id));
    m.state = WrapMarker::State::pending;
    CHECK_OK(write_wrap_marker(root, m));
    SecretBytes key;
    std::string why;
    CHECK_OK(new_wrap_key(key));
    CHECK(store->add(m.id, key, why));
    for (const std::string& failing : {keys, dir.string()}) {
        int faults = 0;
        fs::set_fault_hook_for_test([&](fs::FsOp op, const std::string& path) {
            if (op == fs::FsOp::sync_dir && path == failing) {
                ++faults;
                return Status::fail(ErrorCode::io_error, "injected: name sync");
            }
            return Status::success();
        });
        VaultStore v(root, store);
        const Status st = v.load();
        fs::set_fault_hook_for_test({});
        CHECK_REFUSED(st, ErrorCode::io_error);
        CHECK(faults == 1);
        WrapMarker after;
        CHECK_OK(read_wrap_marker(root, after));
        CHECK(after.state == WrapMarker::State::pending && after.id == m.id);
        CHECK(!is_wrapped_file(dir / "vault" / "keys" / "alpha.nxkey"));
    }
    VaultStore v(root, store);
    CHECK_OK(v.load());
    CHECK(is_wrapped_file(dir / "vault" / "keys" / "alpha.nxkey"));
    PqIdentity back;
    CHECK_OK(v.load_local_identity("alpha", back));
    CHECK(!identity_equal(back, a));
}
#endif

// One seat key file that cannot be read costs only that seat: the vault opens, the seat is unusable, and the
// other seats' keys are wrapped and read as before.
void test_unreadable_seat_key_marks_only_that_seat() {
#if !defined(_WIN32)
    const fs_std::path dir = fresh_dir("unreadable");
    const std::string root = (dir / "vault").string();
    PqIdentity a, b;
    make_unwrapped_vault(root, a, b);
    const fs_std::path bravo = dir / "vault" / "keys" / "bravo.nxkey";
    CHECK(::chmod(bravo.c_str(), 0644) == 0);
    auto store = std::make_shared<MemoryWrapKeyStore>();
    VaultStore v(root, store);
    CHECK_OK(v.load());
    CHECK(v.is_seat_unusable("bravo"));
    CHECK(!v.is_seat_unusable("alpha"));
    CHECK(is_wrapped_file(dir / "vault" / "keys" / "alpha.nxkey"));
    PqIdentity ra, rb;
    CHECK_OK(v.load_local_identity("alpha", ra));
    CHECK(!identity_equal(ra, a));
    CHECK_REFUSED(v.load_local_identity("bravo", rb), ErrorCode::tampered_or_corrupt);
    // Put right, the next open wraps it too.
    CHECK(::chmod(bravo.c_str(), 0600) == 0);
    VaultStore again(root, store);
    CHECK_OK(again.load());
    CHECK(is_wrapped_file(bravo));
    CHECK_OK(again.load_local_identity("bravo", rb));
    CHECK(!identity_equal(rb, b));
#endif
}

#if !defined(_WIN32)
// The server's store follows NEXUS_VAULT_WRAP_DIR (here, a directory in this test's own) and NEXUS_VAULT_WRAP.
void test_server_store_follows_env() {
    const fs_std::path dir = fresh_dir("env");
    const std::string want = (dir / "keys").string();
    CHECK(::unsetenv("NEXUS_VAULT_WRAP") == 0);
    CHECK(::setenv("NEXUS_VAULT_WRAP_DIR", want.c_str(), 1) == 0);
    for (int pass = 0; pass < 2; ++pass) {
        std::shared_ptr<WrapKeyStore> made;
        CHECK_OK(pass == 0 ? make_server_wrap_key_store((dir / "state").string(), made)
                           : make_file_server_wrap_key_store((dir / "state").string(), made));
        auto* file_store = dynamic_cast<FileWrapKeyStore*>(made.get());
        CHECK(file_store != nullptr && file_store->dir() == want && made->directory() == want);
    }
    std::shared_ptr<WrapKeyStore> made;
    CHECK(::setenv("NEXUS_VAULT_WRAP_DIR", (dir / "state" / "inside").string().c_str(), 1) == 0);
    CHECK_REFUSED(make_server_wrap_key_store((dir / "state").string(), made), ErrorCode::invalid_argument);
    CHECK(made == nullptr);
    // A link that leads into the state dir is inside it, whatever its own name.
    fs_std::create_directories(dir / "state");
    fs_std::create_directory_symlink(dir / "state", dir / "looks-outside");
    CHECK(::setenv("NEXUS_VAULT_WRAP_DIR", (dir / "looks-outside" / "keys").string().c_str(), 1) == 0);
    CHECK_REFUSED(make_server_wrap_key_store((dir / "state").string(), made), ErrorCode::invalid_argument);
    CHECK(made == nullptr);
    CHECK(::unsetenv("NEXUS_VAULT_WRAP_DIR") == 0);
    // Unset: beside the state dir.
    CHECK_OK(make_file_server_wrap_key_store((dir / "state").string(), made));
    CHECK(made != nullptr && made->directory() == (dir / "state").string() + "-vault-wrap");
    // Keychain asked for: the file-only maker refuses (it never wraps under a key the server will not find).
    CHECK(::setenv("NEXUS_VAULT_WRAP", "keychain", 1) == 0);
    CHECK_REFUSED(make_file_server_wrap_key_store((dir / "state").string(), made), ErrorCode::invalid_argument);
    CHECK(made == nullptr);
    CHECK(::unsetenv("NEXUS_VAULT_WRAP") == 0);
}
#endif

// The vault takes its wrapping-key store and the configured mas_owner together, as the server gives them: that
// owner's seat gets its _MAS key and another owner's does not, and a wrapped vault holding a _MAS key is refused by
// a store told of no mas_owner.
void test_wrapped_vault_keeps_the_mas_owner_rule() {
    const fs_std::path dir = fresh_dir("mas-owner");
    const std::string root = (dir / "vault").string();
    auto store = std::make_shared<MemoryWrapKeyStore>();
    {
        VaultStore v(root, store, "quill");
        CHECK_OK(v.load());
        CHECK(v.wraps_seat_keys());
        CHECK(v.holds_mas(Owner("quill")) && !v.holds_mas(Owner("harbor")));
        PqIdentity a, b;
        CHECK_OK(v.create_seat_identity("alpha", "alpha", Owner("quill"), a, true, false));
        CHECK_OK(v.create_seat_identity("bravo", "bravo", Owner("harbor"), b, false, false));
        CHECK_OK(v.mint_identity_keys("alpha", a));
        CHECK_OK(v.mint_identity_keys("bravo", b));
        SshKeySelection sa, sb;
        CHECK_OK(v.select_ssh_keys("alpha", sa));
        CHECK_OK(v.select_ssh_keys("bravo", sb));
        CHECK(sa.key_names == (std::vector<std::string>{"ID_ALPHA", "ID_ALPHA_MAS"}));
        CHECK(sb.key_names == (std::vector<std::string>{"ID_BRAVO"}));
    }
    VaultStore again(root, store, "quill");
    CHECK_OK(again.load());
    VaultStore nobody(root, store);
    CHECK_REFUSED(nobody.load(), ErrorCode::owner_scope_denied);
}

// load(false), a job's worker beside the engine's store: it writes nothing at any marker state (no marker, no wrapping
// key, no seat key wrapped), it opens wrapped seat keys once the engine wrapped them, and it refuses a missing key.
void test_load_without_recover_changes_nothing() {
    const fs_std::path dir = fresh_dir("read-only");
    const std::string root = (dir / "vault").string();
    const fs_std::path key_b = dir / "vault" / "keys" / "bravo.nxkey";
    PqIdentity a, b, got;
    make_unwrapped_vault(root, a, b);
    auto store = std::make_shared<MemoryWrapKeyStore>();
    const std::string plain = read_bytes(key_b);
    for (const bool pending : {false, true}) {
        if (pending) {
            WrapMarker m;
            CHECK_OK(new_wrap_id(m.id));
            m.state = WrapMarker::State::pending;
            CHECK_OK(write_wrap_marker(root, m));
        }
        VaultStore v(root, store);
        CHECK_OK(v.load(/*recover=*/false));
        CHECK(!v.wraps_seat_keys());
        CHECK(store->reads == 0 && store->adds == 0);
        CHECK(fs_std::exists(wrap_marker_path(root)) == pending);
        CHECK(read_bytes(key_b) == plain);
        CHECK_OK(v.load_local_identity("bravo", got));
        CHECK(identity_equal(got, b));
    }
    {
        VaultStore engine_store(root, store);
        CHECK_OK(engine_store.load());
        CHECK_OK(engine_store.load_local_identity("alpha", a));
    }
    // A seat key put back in plaintext is the engine's to wrap at its next open, not this one's.
    {
        std::ofstream out(key_b, std::ios::binary | std::ios::trunc);
        out << plain;
    }
    VaultStore v(root, store);
    CHECK_OK(v.load(/*recover=*/false));
    CHECK(v.wraps_seat_keys());
    CHECK(read_bytes(key_b) == plain);
    CHECK_OK(v.load_local_identity("alpha", got));
    CHECK(identity_equal(got, a));
    store->items.clear();
    VaultStore lost(root, store);
    CHECK_REFUSED(lost.load(/*recover=*/false), ErrorCode::missing_key);
    CHECK(store->items.empty() && store->adds == 1);
}

} // namespace

int main(int argc, char** argv) {
    const int asked = cases::run(argc, argv, {
        {"fresh_vault_writes_only_wrapped_keys", test_fresh_vault_writes_only_wrapped_keys},
        {"first_open_migrates_plaintext_keys", test_first_open_migrates_plaintext_keys},
        {"old_plaintext_key_put_back_opens_nothing", test_old_plaintext_key_put_back_opens_nothing},
        {"missing_wrapping_key_is_refused_never_regenerated", test_missing_wrapping_key_is_refused_never_regenerated},
        {"wrong_key_and_unreadable_store_are_refused", test_wrong_key_and_unreadable_store_are_refused},
        {"lost_marker_over_wrapped_keys_is_refused", test_lost_marker_over_wrapped_keys_is_refused},
        {"unwrapped_open_of_wrapped_vault_refuses", test_unwrapped_open_of_wrapped_vault_refuses},
        {"wrapped_key_is_bound_to_its_seat", test_wrapped_key_is_bound_to_its_seat},
        {"failure_at_each_step_resumes", test_failure_at_each_step_resumes},
        {"staged_key_that_cannot_be_read_is_kept", test_staged_key_that_cannot_be_read_is_kept},
        {"seat_file_that_does_not_open_waits", test_seat_file_that_does_not_open_waits},
        {"rekey_writes_wrapped_key", test_rekey_writes_wrapped_key},
        {"marker_round_trip_and_malformed", test_marker_round_trip_and_malformed},
        {"file_store", test_file_store},
        {"resolve_wrap_location", test_resolve_wrap_location},
        {"unreadable_seat_key_marks_only_that_seat", test_unreadable_seat_key_marks_only_that_seat},
        {"wrapped_vault_keeps_the_mas_owner_rule", test_wrapped_vault_keeps_the_mas_owner_rule},
        {"load_without_recover_changes_nothing", test_load_without_recover_changes_nothing},
#if !defined(_WIN32)
        {"server_store_follows_env", test_server_store_follows_env},
        {"key_is_durable_before_the_marker_names_it", test_key_is_durable_before_the_marker_names_it},
#endif
    });
    if (asked != 0) return asked;
    return check::finish("vault_wrap_test");
}
