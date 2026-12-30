#pragma once

#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "nexus/vault/format.h"
#include "nexus/vault/types.h"
#include "nexus/vault/wrap.h"

namespace nexus::app::vault {

// Opaque handle visible across broker / Starlark boundary: names and generation only, zero secret bytes.
struct SecretRef {
    std::string seat;
    std::string name;
    std::uint64_t generation = 0;
};

// Privileged native C++ broker lease: wipes bytes on destruction and never formats or serializes secret material.
class SecretLease {
public:
    SecretLease() = default;
    SecretLease(SecretRef ref, SecretBytes value) : ref_(std::move(ref)), value_(std::move(value)) {}

    const SecretRef& ref() const noexcept { return ref_; }
    const SecretBytes& secret() const noexcept { return value_; }

private:
    SecretRef ref_;
    SecretBytes value_;
};

struct SshKeySelection {
    std::string ai_name;
    Owner owner;
    std::vector<std::string> key_names; // e.g. {"ID_EMMA", "ID_EMMA_MAS"} or {"ID_ALICE"}
    AuditEvent audit;
};

struct VaultJobSpec {
    std::vector<std::string> argv;
    std::vector<std::string> keys;
};

struct PendingSecret {
    std::string seat;
    std::string name;
    SecretBytes value;
    bool is_key_seed = false;
};

// Whether an entry of this name is an account's sign-in (ACCT_...) or an AI's own key (ID_...), however it is spelt: neither
// is ever given to a command, a play or a call that names secrets, nor taken for a value the person was asked for.
[[nodiscard]] bool reserved_secret_name(std::string_view name);

class VaultStore {
public:
    // mas_owner: the owner who holds the mas-bandwidth domain (config key "mas_owner"). Empty: no owner does, so no
    // ID_<NAME>_MAS key is minted, selected, used or accepted from a registry.
    explicit VaultStore(std::string root_dir, std::string mas_owner = {});
    // With a wrapping-key store (nexus/vault/wrap.h): load() wraps every seat key under the key that store holds and
    // refuses to open if that key is missing or wrong; seat keys are written and read only wrapped. Without one (a
    // null store, or the constructor above: tests and tools), seat keys stay as they are on disk, a wrapped seat key
    // is refused, and no plaintext seat key is written into a vault whose keys are wrapped.
    VaultStore(std::string root_dir, std::shared_ptr<WrapKeyStore> wrap_store, std::string mas_owner = {});

    // True once load() opened the vault's wrapping key: seat keys are wrapped on disk.
    bool wraps_seat_keys() const noexcept { return !wrap_key_.empty(); }

    const std::string& root_dir() const noexcept { return root_dir_; }
    const std::string& mas_owner() const noexcept { return mas_owner_; }
    // True only for a non-empty owner equal to the configured mas_owner.
    bool holds_mas(const Owner& owner) const noexcept { return !mas_owner_.empty() && owner == mas_owner_; }

    // Initializes or loads registry from <root_dir> safely.
    // With `recover` false it replays nothing: a change another store has in progress is left to it, and the registry and
    // seat files are read as they were before that change (for a lease on a job's worker beside the engine's store).
    // Nor does it make a wrapping key or a marker, or wrap a seat key: it takes the wrapping key an active marker names,
    // refused if that key is missing or wrong, and with no active marker it opens as with no wrapping-key store.
    Status load(bool recover = true);

    // Sets an optional PQ-only recovery recipient (refuses classical/invalid recipients loudly).
    Status set_recovery_recipient(std::string_view pq_recipient);
    const std::string& recovery_recipient() const noexcept { return recovery_recipient_; }

    // Seat registration (One Seat Per AI + PQ recipients only).
    Status register_seat(std::string_view seat, std::string_view ai_name, Owner owner,
                         std::string_view pq_recipient, bool is_admin = false, bool is_server = false);

    // Creates a fresh PQ identity saved durably (0600) under <root_dir>/keys/<seat>.nxkey and registers the seat.
    Status create_seat_identity(std::string_view seat, std::string_view ai_name, Owner owner,
                                PqIdentity& identity_out, bool is_admin = false, bool is_server = false);

    // Updates a non-server seat's persisted is_admin flag in registry.nvmeta (e.g. promotion or demotion from ais.json).
    Status set_seat_admin(std::string_view seat, bool is_admin);

    // Verifies a presented PQ identity matches the seat's registered PQ recipient, failing loudly on mismatch
    // with seat name, expected recipient, presented recipient, and exact fix.
    Status verify_seat_identity(std::string_view caller_ai, std::string_view target_seat,
                                const PqIdentity& identity, SeatRecord* record_out = nullptr) const;

    Status load_local_identity(std::string_view seat, PqIdentity& identity_out) const;
    const SeatRecord* find_seat(std::string_view seat) const noexcept;
    std::vector<SeatRecord> list_seats() const;
    Status load_seat_payload(std::string_view caller_ai, std::string_view target_seat,
                             const PqIdentity& identity, VaultPayload& out,
                             bool allow_uninitialized_empty = false) const;
    // (whose seat, the secret's name, its value)
    using SecretObserver = std::function<void(std::string_view, std::string_view, const SecretBytes&)>;
    void set_secret_observer(SecretObserver cb) { secret_observer_ = std::move(cb); }
    void mark_seat_unusable(std::string_view seat, std::string reason);
    bool is_seat_unusable(std::string_view seat) const noexcept { return unusable_seats_.find(seat) != unusable_seats_.end(); }

    // One-chance secret persistence (ReceivedNeverDropped): accepts secret bytes and attempts durable write to
    // <root_dir>/seats/<seat>.nv2. On disk failure, holds value in pending_ and returns held_pending_durability
    // rather than dropping it. Calling flush_pending() retries all held writes until durable.
    Status accept_secret(std::string_view seat, std::string_view name, const SecretBytes& value,
                         const PqIdentity& seat_key, std::size_t symmetric_bits = 256);

    Status flush_pending(const std::map<std::string, PqIdentity>& seat_keys, std::size_t* flushed_out = nullptr);
    // Removes a named secret (/logout): the seat's payload without it, sealed again and replaced durably, under the
    // seat's lock and after pending intents are finished, as upsert_seat_payload writes. A seat or name that is not
    // there is success: a logout removes what is there, never what is not.
    Status remove_secret(std::string_view seat, std::string_view name, const PqIdentity& identity);
    // Lets go of a held value, wiped, whose caller keeps it itself or has told its asker it was not stored.
    void forget_pending(std::string_view seat, std::string_view name);
    std::size_t pending_count() const noexcept { return pending_.size(); }
    bool has_pending_for(std::string_view seat, std::string_view name) const noexcept;

    // Unwrap and name listing (enforces seat binding & loud mismatch diagnosis).
    Status unwrap_secret(std::string_view caller_ai, std::string_view target_seat, std::string_view name,
                         const PqIdentity& identity, SecretBytes& value_out);

    Status list_secret_names(std::string_view caller_ai, std::string_view target_seat, const PqIdentity& identity,
                             std::vector<std::string>& names_out);

    // Rekey a seat to a new PQ recipient (refuses classic/mixed, swaps recipient cleanly).
    Status rekey_seat(std::string_view seat, const PqIdentity& old_or_recovery_identity,
                      std::string_view new_pq_recipient, bool update_local_key = false,
                      const PqIdentity* new_identity = nullptr);

    // Mints per-AI PQ hybrid (ML-DSA-65 + Ed25519) SSH & package-signing keypairs into the seat's encrypted
    // vault (`ID_<NAME>`, plus `ID_<NAME>_MAS` iff holds_mas(owner)). Refuses classical-only algorithms.
    Status mint_identity_keys(std::string_view seat, const PqIdentity& identity,
                              std::string_view algorithm = "ml-dsa-65+ed25519");

    // Non-secret public key view (`ssh-mldsa65-ed25519@nexus.dev ...`).
    std::vector<MintedKeyPublic> public_keys(std::string_view seat) const;

    // Owner-scoped SSH key selection (#961): server-recorded owner governs ID_<NAME> vs ID_<NAME>_MAS.
    Status select_ssh_keys(std::string_view seat, SshKeySelection& out);

    // Signs payload inside the vault boundary; private key bytes never leave VaultStore.
    Status sign_with_minted_key(std::string_view caller_ai, std::string_view target_seat,
                                std::string_view key_name, const PqIdentity& identity,
                                const void* msg, std::size_t msg_len, std::string_view context,
                                std::vector<std::uint8_t>& signature_out);

    bool verify_with_minted_key(std::string_view seat, std::string_view key_name,
                                const void* msg, std::size_t msg_len, std::string_view context,
                                const std::vector<std::uint8_t>& signature) const;

    // Broker handoff by name/handle only (no Starlark / AI serialization).
    Status make_secret_ref(std::string_view seat, std::string_view name, const PqIdentity& identity, SecretRef& ref_out);
    Status acquire_broker_lease(std::string_view broker_name, const SecretRef& ref, const PqIdentity& identity,
                                std::unique_ptr<SecretLease>& lease_out);

    // secrets.exec is strictly admin-only per v2 security roadmap (#961). Non-admin callers are refused loudly.
    Status authorize_secrets_exec(std::string_view caller_seat, AuditEvent* audit_out = nullptr);

    // Validates an operator-installed job spec (regular 0600/no-group/other file, no symlinks, absolute argv[0],
    // valid env key names).
    static Status validate_operator_job_file(const std::string& path, VaultJobSpec& out);

    const std::vector<AuditEvent>& audit_log() const noexcept { return audit_; }

private:
    std::string seat_file_path(std::string_view seat) const;
    std::string key_file_path(std::string_view seat) const;
    std::string registry_path() const;
    std::string lock_path(std::string_view seat) const;
    std::string registry_lock_path() const;
    std::string intent_file_path(std::string_view seat) const;
    Status save_registry();
    Status save_registry_unlocked();
    Status recover_intents();
    Status upsert_seat_payload(std::string_view seat, std::string_view name, const SecretBytes& value,
                               bool is_key_seed, const PqIdentity& identity, std::size_t symmetric_bits);
    void record_audit(AuditEvent ev);
    // With `may_change` false it writes nothing (load without recover).
    Status open_wrap(bool may_change);
    // Seats with a keys/<seat>.nxkey, sorted; a vault with no keys directory yet has none. Refused when the
    // directory is there but cannot be listed (a seat key left unread would be left unwrapped).
    Status seat_key_files(std::vector<std::string>& seats) const;
    // One plaintext seat key file (`raw`) of a vault made before keys were wrapped: the seat gets a new identity, its
    // secrets resealed to it and its key written only wrapped, so the plaintext key in an older backup of the state
    // directory opens nothing written from now on. A seat whose vault file does not open is unusable, its key left for the next
    // open; a key that is no registered seat's is wrapped as it is.
    Status wrap_plain_seat_key(const std::string& seat, const SecretBytes& raw);
    Status to_seat_key_file(std::string_view seat, std::string& encoded) const;
    Status from_seat_key_file(std::string_view seat, SecretBytes& file_bytes) const;

    std::string root_dir_;
    std::string mas_owner_;
    std::string recovery_recipient_;
    std::map<std::string, SeatRecord, std::less<>> seats_;
    SecretObserver secret_observer_;
    Status check_seat_usable(std::string_view seat) const;
    std::map<std::string, std::string, std::less<>> unusable_seats_;
    std::vector<PendingSecret> pending_;
    std::vector<AuditEvent> audit_;
    std::shared_ptr<WrapKeyStore> wrap_store_;
    SecretBytes wrap_key_; // held for the store's life, wiped when it ends
    std::string wrap_id_;
};

} // namespace nexus::app::vault
