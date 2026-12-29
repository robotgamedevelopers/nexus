#include "nexus/vault/wrap.h"

#include "nexus/vault/crypto.h"
#include "nexus/vault/format.h"
#include "nexus/vault/fs.h"
#include "nexus/vault/vault.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <sstream>
#include <vector>

namespace nexus::app::vault {
namespace {

constexpr std::string_view kKeyFileMagic = "NXWRAPK1";
constexpr std::string_view kMarkerHeader = "# nexus-vault-wrap-v1";
constexpr std::string_view kCheckLabel = "nexus vault wrap-key check v1";
constexpr std::string_view kSealInfo = "nexus vault seat-key wrap v1";
constexpr std::size_t kSaltBytes = 32;
constexpr std::size_t kIdHexChars = kWrapIdBytes * 2;
constexpr std::size_t kHeaderBytes = 8 + kIdHexChars + kSaltBytes + crypto::kChaChaNonceBytes;

bool is_lower_hex(std::string_view s, std::size_t want) {
    if (s.size() != want) return false;
    for (char c : s) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

std::string seal_aad(std::string_view seat, std::string_view id) {
    std::string aad(kWrappedSeatKeyMagic);
    aad += id;
    aad.push_back('\0');
    aad += seat;
    return aad;
}

bool derive_seal_key(const SecretBytes& wrap_key, const std::uint8_t* salt, SecretBytes& out) {
    out = SecretBytes(crypto::kAeadKeyBytes);
    return crypto::hkdf_sha256(salt, kSaltBytes, wrap_key.data(), wrap_key.size(), kSealInfo.data(), kSealInfo.size(),
                               out.data(), out.size());
}

// Component-wise: is `inner` equal to or under `outer`? Both lexically normal and absolute.
bool under_or_equal(const std::filesystem::path& inner, const std::filesystem::path& outer) {
    auto i = inner.begin();
    for (auto o = outer.begin(); o != outer.end(); ++o, ++i) {
        if (o->empty()) continue; // a trailing separator
        if (i == inner.end() || *i != *o) return false;
    }
    return true;
}

// Every walled program on Linux may read these (app/wall/policy.cpp, linux_system_roots, and /dev/shm), and a Landlock
// grant cannot be narrowed under them: a wrapping key there would be readable from inside the wall.
constexpr std::string_view kReadableInEveryWall[] = {"/usr", "/bin", "/sbin", "/lib", "/lib64", "/etc",
                                                     "/run/systemd/resolve", "/dev", "/proc"};

// And on macOS these besides (app/wall/policy.cpp, darwin_system_roots).
constexpr std::string_view kReadableInEveryMacWall[] = {
    "/opt/homebrew", "/opt/local", "/System", "/Library/Developer", "/Library/Frameworks", "/Library/Apple",
    "/Library/Java", "/private/etc", "/private/var/select", "/private/var/db/timezone",
    "/private/var/run/com.apple.security.cryptexd/mnt"};

std::filesystem::path clean(std::string_view p) {
    std::string s(p);
    while (s.size() > 1 && (s.back() == '/' || s.back() == '\\')) s.pop_back();
    return std::filesystem::path(s).lexically_normal();
}

std::string env_value(const char* name) {
#if defined(_WIN32)
    char* value = nullptr;
    std::size_t len = 0;
    if (_dupenv_s(&value, &len, name) != 0 || value == nullptr) return {};
    std::string out(value);
    std::free(value);
    return out;
#else
    const char* value = std::getenv(name);
    return value ? std::string(value) : std::string();
#endif
}

} // namespace

// ---------------------------------------------------------------------------------------------------------------
// FileWrapKeyStore

std::string FileWrapKeyStore::where(std::string_view id) const { return dir_ + "/" + std::string(id) + ".key"; }

WrapRead FileWrapKeyStore::read(std::string_view id, SecretBytes& key_out, std::string& why) {
    key_out.clear();
    if (!is_lower_hex(id, kIdHexChars)) {
        why = "malformed wrapping key id";
        return WrapRead::failed;
    }
    SecretBytes raw;
    const Status rs = fs::secure_read_file(where(id), 4096, raw, true);
    if (rs.code == ErrorCode::missing_key) return WrapRead::missing;
    if (!rs.ok()) {
        why = rs.format();
        return WrapRead::failed;
    }
    if (raw.size() != kKeyFileMagic.size() + kWrapKeyBytes ||
        std::memcmp(raw.data(), kKeyFileMagic.data(), kKeyFileMagic.size()) != 0) {
        why = "not a wrapping key file: " + where(id);
        return WrapRead::failed;
    }
    key_out.assign(raw.data() + kKeyFileMagic.size(), kWrapKeyBytes);
    return WrapRead::found;
}

bool FileWrapKeyStore::add(std::string_view id, const SecretBytes& key, std::string& why) {
    if (!is_lower_hex(id, kIdHexChars) || key.size() != kWrapKeyBytes) {
        why = "malformed wrapping key or id";
        return false;
    }
    if (const Status ds = fs::ensure_private_dir(dir_); !ds.ok()) {
        why = ds.format();
        return false;
    }
    // Never written over, by the file system itself: the key is linked into place, which fails if a file is there.
    SecretBytes body(kKeyFileMagic.size() + kWrapKeyBytes);
    std::memcpy(body.data(), kKeyFileMagic.data(), kKeyFileMagic.size());
    std::memcpy(body.data() + kKeyFileMagic.size(), key.data(), kWrapKeyBytes);
    bool existed = false;
    const Status ws = fs::durable_create_new(where(id), body.data(), body.size(), &existed);
    if (!ws.ok()) {
        why = existed ? "an item is already there, and is not written over: " + where(id) : ws.format();
        return false;
    }
    return true;
}

bool FileWrapKeyStore::settle(std::string_view id, std::string& why) {
    // The key's name in its directory, then the directory's name in its parent: a power loss that took either would
    // take the key, and every seat key wrapped under it.
    for (const std::string& path : {where(id), dir_}) {
        if (const Status ps = fs::sync_parent_of(path); !ps.ok()) {
            why = ps.format();
            return false;
        }
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// Where the key is kept

Status resolve_wrap_location(std::string_view state_dir, std::string_view env_wrap_dir,
                             std::string_view env_wrap_mode, bool apple, WrapLocation& out) {
    out = WrapLocation{};
    const std::filesystem::path state = clean(state_dir);
    if (state_dir.empty() || !state.is_absolute() || state == state.root_path()) {
        return Status::fail(ErrorCode::invalid_argument,
                            "the state directory must be an absolute path that is not a filesystem root");
    }
    if (env_wrap_mode == "keychain") {
        // Only when asked for (wrap.h says why the file store is the default, macOS included).
        if (!apple) {
            return Status::fail(ErrorCode::invalid_argument, "NEXUS_VAULT_WRAP=keychain: no keychain on this platform",
                                {}, {}, {}, "unset NEXUS_VAULT_WRAP for the file store beside the state directory");
        }
        if (!env_wrap_dir.empty()) {
            return Status::fail(ErrorCode::invalid_argument,
                                "NEXUS_VAULT_WRAP=keychain and NEXUS_VAULT_WRAP_DIR name two places for one key", {},
                                {}, {}, "unset one of them");
        }
        out.kind = WrapLocation::Kind::keychain;
        return Status::success();
    }
    if (!env_wrap_mode.empty() && env_wrap_mode != "file") {
        return Status::fail(ErrorCode::invalid_argument,
                            "NEXUS_VAULT_WRAP must be file or keychain, not '" + std::string(env_wrap_mode) + "'");
    }
    std::filesystem::path dir;
    if (!env_wrap_dir.empty()) {
        dir = clean(env_wrap_dir);
        if (!dir.is_absolute()) {
            return Status::fail(ErrorCode::invalid_argument,
                                "NEXUS_VAULT_WRAP_DIR must be an absolute path, not '" + std::string(env_wrap_dir) + "'",
                                {}, {}, {}, "set NEXUS_VAULT_WRAP_DIR to an absolute directory outside the state "
                                            "directory, or unset it");
        }
    } else {
        dir = std::filesystem::path(state.string() + "-vault-wrap");
    }
    if (under_or_equal(dir, state) || under_or_equal(state, dir)) {
        return Status::fail(ErrorCode::invalid_argument,
                            "the vault's wrapping key directory " + dir.string() +
                                " must be outside the state directory " + state.string(),
                            {}, {}, {}, "set NEXUS_VAULT_WRAP_DIR to a directory outside " + state.string());
    }
    std::vector<std::string_view> open_roots(std::begin(kReadableInEveryWall), std::end(kReadableInEveryWall));
    if (apple) open_roots.insert(open_roots.end(), std::begin(kReadableInEveryMacWall), std::end(kReadableInEveryMacWall));
    for (const std::string_view root : open_roots) {
        if (under_or_equal(dir, std::filesystem::path(root))) {
            return Status::fail(ErrorCode::invalid_argument,
                                "the vault's wrapping key directory " + dir.string() + " is under " + std::string(root) +
                                    ", which every walled program may read",
                                {}, {}, {}, "set NEXUS_VAULT_WRAP_DIR to a directory outside the system's own");
        }
    }
    out.kind = WrapLocation::Kind::file;
    out.dir = dir.string();
    return Status::success();
}

Status server_wrap_location(std::string_view state_dir, WrapLocation& out) {
#if defined(__APPLE__)
    constexpr bool apple = true;
#else
    constexpr bool apple = false;
#endif
    const std::string mode = env_value("NEXUS_VAULT_WRAP");
    WrapLocation loc;
    out = WrapLocation{};
    if (Status rs = resolve_wrap_location(state_dir, env_value("NEXUS_VAULT_WRAP_DIR"), mode, apple, loc); !rs.ok()) {
        return rs;
    }
    if (loc.kind == WrapLocation::Kind::file) {
        // The same rules hold where the two really are: a link on the way must not put the key inside the state
        // directory or under a system root.
        std::error_code state_ec, dir_ec;
        const auto real_state = std::filesystem::weakly_canonical(clean(state_dir), state_ec);
        const auto real_dir = std::filesystem::weakly_canonical(std::filesystem::path(loc.dir), dir_ec);
        if (state_ec || dir_ec) {
            return Status::fail(ErrorCode::io_error, "cannot resolve the vault's wrapping key directory " + loc.dir +
                                                         " against the state directory " + std::string(state_dir));
        }
        WrapLocation real;
        if (Status rs = resolve_wrap_location(real_state.string(), real_dir.string(), mode, apple, real); !rs.ok()) {
            return rs;
        }
    }
    out = loc;
    return Status::success();
}

Status make_file_server_wrap_key_store(std::string_view state_dir, std::shared_ptr<WrapKeyStore>& out) {
    out.reset();
    WrapLocation loc;
    if (Status rs = server_wrap_location(state_dir, loc); !rs.ok()) return rs;
    if (loc.kind != WrapLocation::Kind::file) {
        return Status::fail(ErrorCode::invalid_argument,
                            "this server keeps the vault's wrapping key in the keychain (NEXUS_VAULT_WRAP=keychain), "
                            "which this program cannot reach",
                            {}, {}, {}, "pass the server's own wrapping-key store, or unset NEXUS_VAULT_WRAP");
    }
    out = std::make_shared<FileWrapKeyStore>(loc.dir);
    return Status::success();
}

// ---------------------------------------------------------------------------------------------------------------
// Keys, ids and check values

Status new_wrap_id(std::string& id_out) {
    std::uint8_t raw[kWrapIdBytes];
    if (!crypto::random_bytes(raw, sizeof raw)) {
        return Status::fail(ErrorCode::io_error, "no randomness for a wrapping key id");
    }
    id_out = crypto::hex_encode(raw, sizeof raw);
    return Status::success();
}

Status new_wrap_key(SecretBytes& key_out) {
    key_out = SecretBytes(kWrapKeyBytes);
    if (!crypto::random_bytes(key_out.data(), key_out.size())) {
        key_out.clear();
        return Status::fail(ErrorCode::io_error, "no randomness for a wrapping key");
    }
    return Status::success();
}

std::string wrap_key_check(const SecretBytes& key) {
    const auto mac = crypto::hmac_sha256(key.data(), key.size(), kCheckLabel.data(), kCheckLabel.size());
    return crypto::hex_encode(mac.data(), mac.size());
}

// ---------------------------------------------------------------------------------------------------------------
// Seat key files

bool is_wrapped_seat_key(const SecretBytes& file_bytes) noexcept {
    return file_bytes.size() >= kWrappedSeatKeyMagic.size() &&
           std::memcmp(file_bytes.data(), kWrappedSeatKeyMagic.data(), kWrappedSeatKeyMagic.size()) == 0;
}

std::string wrapped_seat_key_id(const SecretBytes& file_bytes) {
    if (!is_wrapped_seat_key(file_bytes) || file_bytes.size() < kHeaderBytes) return {};
    return std::string(reinterpret_cast<const char*>(file_bytes.data()) + 8, kIdHexChars);
}

Status seal_seat_key(std::string_view seat, std::string_view id, const SecretBytes& wrap_key,
                     std::string_view plain_key_file, std::vector<std::uint8_t>& out) {
    out.clear();
    if (!is_lower_hex(id, kIdHexChars) || wrap_key.size() != kWrapKeyBytes || plain_key_file.empty()) {
        return Status::fail(ErrorCode::invalid_argument, "cannot wrap a seat key: malformed id, key or input",
                            std::string(seat));
    }
    std::uint8_t salt_nonce[kSaltBytes + crypto::kChaChaNonceBytes];
    if (!crypto::random_bytes(salt_nonce, sizeof salt_nonce)) {
        return Status::fail(ErrorCode::io_error, "no randomness to wrap a seat key", std::string(seat));
    }
    SecretBytes k;
    if (!derive_seal_key(wrap_key, salt_nonce, k)) {
        return Status::fail(ErrorCode::io_error, "key derivation failed while wrapping a seat key", std::string(seat));
    }
    const std::string aad = seal_aad(seat, id);
    std::vector<std::uint8_t> ct;
    if (!crypto::chacha20_poly1305_seal(k.data(), salt_nonce + kSaltBytes, aad.data(), aad.size(),
                                        plain_key_file.data(), plain_key_file.size(), ct)) {
        return Status::fail(ErrorCode::io_error, "sealing failed while wrapping a seat key", std::string(seat));
    }
    out.reserve(kHeaderBytes + ct.size());
    out.insert(out.end(), kWrappedSeatKeyMagic.begin(), kWrappedSeatKeyMagic.end());
    out.insert(out.end(), id.begin(), id.end());
    out.insert(out.end(), salt_nonce, salt_nonce + sizeof salt_nonce);
    out.insert(out.end(), ct.begin(), ct.end());
    return Status::success();
}

Status open_seat_key(std::string_view seat, std::string_view id, const SecretBytes& wrap_key,
                     const SecretBytes& file_bytes, SecretBytes& plain_out) {
    plain_out.clear();
    if (!is_wrapped_seat_key(file_bytes) || file_bytes.size() < kHeaderBytes + crypto::kTagBytes) {
        return Status::fail(ErrorCode::tampered_or_corrupt, "seat key file is not a wrapped seat key",
                            std::string(seat));
    }
    if (wrapped_seat_key_id(file_bytes) != id) {
        return Status::fail(ErrorCode::registry_drift,
                            "seat key is wrapped under another wrapping key than this vault's", std::string(seat), {},
                            {}, "restore the seat key file from the same backup as the vault's wrap.nvmeta");
    }
    const std::uint8_t* salt = file_bytes.data() + 8 + kIdHexChars;
    const std::uint8_t* nonce = salt + kSaltBytes;
    SecretBytes k;
    if (!derive_seal_key(wrap_key, salt, k)) {
        return Status::fail(ErrorCode::io_error, "key derivation failed while unwrapping a seat key",
                            std::string(seat));
    }
    const std::string aad = seal_aad(seat, id);
    if (!crypto::chacha20_poly1305_open(k.data(), nonce, aad.data(), aad.size(), file_bytes.data() + kHeaderBytes,
                                        file_bytes.size() - kHeaderBytes, plain_out)) {
        plain_out.clear();
        return Status::fail(ErrorCode::tampered_or_corrupt,
                            "wrapped seat key does not open for seat '" + std::string(seat) + "'", std::string(seat),
                            {}, {}, "restore keys/" + std::string(seat) + ".nxkey from backup, or rekey the seat "
                                    "with the recovery key");
    }
    return Status::success();
}

// ---------------------------------------------------------------------------------------------------------------
// The marker

std::string wrap_marker_path(const std::string& vault_root) { return vault_root + "/wrap.nvmeta"; }

Status read_wrap_marker(const std::string& vault_root, WrapMarker& out) {
    out = WrapMarker{};
    std::string text;
    const Status rs = fs::secure_read_public_file(wrap_marker_path(vault_root), 4096, text);
    if (rs.code == ErrorCode::missing_key) return Status::success();
    if (!rs.ok()) return rs;
    std::istringstream in(text);
    std::string line;
    bool header = false;
    std::string state;
    while (std::getline(in, line)) {
        if (!header) {
            if (line != kMarkerHeader) break;
            header = true;
            continue;
        }
        if (line.rfind("STATE\t", 0) == 0) state = line.substr(6);
        else if (line.rfind("ID\t", 0) == 0) out.id = line.substr(3);
        else if (line.rfind("CHECK\t", 0) == 0) out.check = line.substr(6);
        else if (!line.empty()) {
            header = false;
            break;
        }
    }
    const bool id_ok = is_lower_hex(out.id, kIdHexChars);
    if (header && id_ok && state == "pending" && out.check.empty()) {
        out.state = WrapMarker::State::pending;
        return Status::success();
    }
    if (header && id_ok && state == "active" && is_lower_hex(out.check, 64)) {
        out.state = WrapMarker::State::active;
        return Status::success();
    }
    out = WrapMarker{};
    return Status::fail(ErrorCode::tampered_or_corrupt, "the vault's wrap.nvmeta is malformed", {}, {}, {},
                        "restore " + wrap_marker_path(vault_root) + " from the backup the vault came from");
}

Status write_wrap_marker(const std::string& vault_root, const WrapMarker& marker) {
    if (marker.state == WrapMarker::State::absent || !is_lower_hex(marker.id, kIdHexChars) ||
        (marker.state == WrapMarker::State::active) != !marker.check.empty()) {
        return Status::fail(ErrorCode::invalid_argument, "malformed wrap marker");
    }
    std::string body(kMarkerHeader);
    body += "\nSTATE\t";
    body += marker.state == WrapMarker::State::active ? "active" : "pending";
    body += "\nID\t" + marker.id + "\n";
    if (!marker.check.empty()) body += "CHECK\t" + marker.check + "\n";
    return fs::durable_replace(wrap_marker_path(vault_root), body.data(), body.size());
}

// ---------------------------------------------------------------------------------------------------------------
// VaultStore's open pass and its seat key files (models/VaultWrap.tla names each step)

Status VaultStore::seat_key_files(std::vector<std::string>& seats) const {
    namespace fs_std = std::filesystem;
    seats.clear();
    const std::string dir = root_dir_ + "/keys";
    std::error_code ec;
    if (!fs_std::exists(fs_std::symlink_status(dir, ec))) return Status::success();
    for (fs_std::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const fs_std::path p = it->path();
        if (p.extension() != ".nxkey") continue;
        const std::string seat = p.stem().string();
        if (is_valid_seat_name(seat)) seats.push_back(seat);
    }
    if (ec) return Status::fail(ErrorCode::io_error, "cannot list " + dir + ": " + ec.message());
    std::sort(seats.begin(), seats.end());
    return Status::success();
}

Status VaultStore::open_wrap(bool may_change) {
    wrap_key_.clear();
    wrap_id_.clear();
    if (!wrap_store_) return Status::success();

    WrapMarker marker;
    if (Status ms = read_wrap_marker(root_dir_, marker); !ms.ok()) return ms;
    // Not yet wrapped, and this open may not wrap it: a plaintext seat key opens as it is, a wrapped one is refused
    // (from_seat_key_file).
    if (!may_change && marker.state != WrapMarker::State::active) return Status::success();
    if (marker.state != WrapMarker::State::active) {
        // Refuse: wrapped seat keys with no active marker means the marker was lost (a partial restore, a deleted
        // file). A new id and key would leave those seat keys under a key the vault no longer names.
        std::vector<std::string> seats;
        if (Status ls = seat_key_files(seats); !ls.ok()) return ls;
        for (const std::string& seat : seats) {
            SecretBytes raw;
            if (!fs::secure_read_file(key_file_path(seat), 16384, raw, true).ok() || !is_wrapped_seat_key(raw)) continue;
            return Status::fail(ErrorCode::tampered_or_corrupt,
                                "seat keys in this vault are wrapped, but its wrap.nvmeta is missing or not active; "
                                "the vault is not opened and no new wrapping key is made",
                                seat, {}, {},
                                "restore " + wrap_marker_path(root_dir_) +
                                    " from the backup the vault came from (it names the wrapping key's id)");
        }
    }
    if (marker.state == WrapMarker::State::absent) {
        // WritePending: choose the id first, so a crash before the key is stored never leaves a key the vault forgot.
        if (Status is = new_wrap_id(marker.id); !is.ok()) return is;
        marker.state = WrapMarker::State::pending;
        if (Status ws = write_wrap_marker(root_dir_, marker); !ws.ok()) return ws;
    }

    const std::string where = wrap_store_->where(marker.id);
    SecretBytes key;
    std::string why;
    const WrapRead got = wrap_store_->read(marker.id, key, why);
    if (got == WrapRead::failed) {
        return Status::fail(ErrorCode::io_error,
                            "the vault's wrapping key could not be read from " + where + ": " + why, {}, {}, {},
                            "make " + where + " readable to this server (unlock the keychain, or restore the "
                            "file's owner and 0600 mode) and start it again; nothing in the vault was changed");
    }
    if (marker.state == WrapMarker::State::pending) {
        if (got == WrapRead::missing) {
            // AddKey: a new key, added (never over an item), then read back before the marker names it.
            if (Status ks = new_wrap_key(key); !ks.ok()) return ks;
            if (!wrap_store_->add(marker.id, key, why)) {
                return Status::fail(ErrorCode::io_error, "the vault's wrapping key could not be stored at " + where +
                                                             ": " + why);
            }
            SecretBytes back;
            if (wrap_store_->read(marker.id, back, why) != WrapRead::found || back.size() != key.size() ||
                !crypto::ct_equal(back.data(), key.data(), key.size())) {
                return Status::fail(ErrorCode::io_error,
                                    "the wrapping key read back from " + where + " is not the one just stored");
            }
        }
        if (!wrap_store_->settle(marker.id, why)) {
            return Status::fail(ErrorCode::io_error, "the vault's wrapping key at " + where +
                                                         " could not be made durable: " + why,
                                {}, {}, {}, "start the server again; no seat key was wrapped under it");
        }
        // Activate.
        marker.check = wrap_key_check(key);
        marker.state = WrapMarker::State::active;
        if (Status ws = write_wrap_marker(root_dir_, marker); !ws.ok()) return ws;
    } else if (got == WrapRead::missing) {
        // Refuse: every seat key is wrapped under this key; a new one would lose them all.
        return Status::fail(ErrorCode::missing_key,
                            "the vault's wrapping key is missing from " + where +
                                "; the vault is not opened and no new key is made, since every seat key is "
                                "wrapped under it",
                            {}, {}, {},
                            "restore the wrapping key to " + where +
                                " from the backup kept with it, or recover each seat with the recovery key");
    } else {
        const std::string check = wrap_key_check(key);
        if (check.size() != marker.check.size() ||
            !crypto::ct_equal(check.data(), marker.check.data(), check.size())) {
            return Status::fail(ErrorCode::registry_drift,
                                "the wrapping key at " + where + " is not the one this vault's seat keys are "
                                "wrapped under; the vault is not opened",
                                {}, {}, {}, "restore the vault's own wrapping key to " + where);
        }
    }
    wrap_key_ = std::move(key);
    wrap_id_ = marker.id;
    if (!may_change) return Status::success();

    // For each seat key still in plaintext, StageRekey then WrapOne: the migration of a vault made before keys were
    // wrapped. (A WrapOne a crash left staged was finished by recover_intents before this pass.)
    std::vector<std::string> seats;
    if (Status ls = seat_key_files(seats); !ls.ok()) return ls;
    for (const std::string& seat : seats) {
        const std::string path = key_file_path(seat);
        SecretBytes raw;
        if (Status rs = fs::secure_read_file(path, 16384, raw, true); !rs.ok()) {
            // One unreadable key file costs only its own seat, as before this pass: the rest of the vault opens.
            mark_seat_unusable(seat, "seat key file unreadable at open: " + rs.message);
            continue;
        }
        if (is_wrapped_seat_key(raw)) continue;
        if (Status ws = wrap_plain_seat_key(seat, raw); !ws.ok()) return ws;
    }
    return Status::success();
}

Status VaultStore::wrap_plain_seat_key(const std::string& seat, const SecretBytes& raw) {
    PqIdentity old_id;
    const Status ds = decode_private_identity(raw.view_utf8(), old_id);
    const SeatRecord* rec = find_seat(seat);
    if (ds.ok() && rec != nullptr && rec->pq_recipient == old_id.pub.bech32) {
        VaultPayload payload;
        if (Status opens = load_seat_payload({}, seat, old_id, payload, /*allow_uninitialized_empty=*/true); !opens.ok()) {
            // Its secrets cannot be resealed now. Wrapped as it is, the key would never be looked at again and would
            // open the seat's file once that is put right: the seat waits, unusable, for an open that can do it.
            mark_seat_unusable(seat, "seat vault file does not open, so its plaintext key was not replaced: " + opens.message);
            return Status::success();
        }
        // rekey_seat's commit intent makes this one step across a crash: either the seat's file is still the old one
        // and the next open does it again, or recover_intents finishes it with the staged key, already wrapped.
        PqIdentity new_id;
        if (Status gs = generate_pq_identity(new_id); !gs.ok()) return gs;
        if (Status rs = rekey_seat(seat, old_id, new_id.pub.bech32, /*update_local_key=*/true, &new_id); !rs.ok()) {
            return rs;
        }
        record_audit({"wrap_seat_key", {}, seat, {}, {}, "ok", "under a new identity"});
        return Status::success();
    }
    // Damaged, or not the key of a registered seat: it opens nothing here. It is wrapped as it is, and refused if used.
    std::vector<std::uint8_t> sealed;
    if (Status ss = seal_seat_key(seat, wrap_id_, wrap_key_, raw.view_utf8(), sealed); !ss.ok()) return ss;
    if (Status ws = fs::durable_replace(key_file_path(seat), sealed.data(), sealed.size()); !ws.ok()) return ws;
    record_audit({"wrap_seat_key", {}, seat, {}, {}, "ok", "not the key of a registered seat"});
    return Status::success();
}

Status VaultStore::to_seat_key_file(std::string_view seat, std::string& encoded) const {
    if (wrap_key_.empty()) {
        std::error_code ec;
        if (std::filesystem::exists(wrap_marker_path(root_dir_), ec)) {
            wipe_memory(encoded.data(), encoded.size());
            encoded.clear();
            return Status::fail(ErrorCode::missing_key,
                                "this vault's seat keys are wrapped and it was opened without its wrapping key; "
                                "no plaintext seat key is written into it",
                                std::string(seat), {}, {}, "open the vault with its wrapping-key store");
        }
        return Status::success();
    }
    std::vector<std::uint8_t> sealed;
    Status ss = seal_seat_key(seat, wrap_id_, wrap_key_, encoded, sealed);
    wipe_memory(encoded.data(), encoded.size());
    encoded.clear();
    if (!ss.ok()) return ss;
    encoded.assign(reinterpret_cast<const char*>(sealed.data()), sealed.size());
    return Status::success();
}

Status VaultStore::from_seat_key_file(std::string_view seat, SecretBytes& file_bytes) const {
    const bool wrapped = is_wrapped_seat_key(file_bytes);
    if (wrapped && wrap_key_.empty()) {
        file_bytes.clear();
        return Status::fail(ErrorCode::missing_key,
                            "seat key for '" + std::string(seat) + "' is wrapped and this vault was opened without "
                            "its wrapping key",
                            std::string(seat), {}, {}, "open the vault with its wrapping-key store");
    }
    if (!wrapped && !wrap_key_.empty()) {
        file_bytes.clear();
        return Status::fail(ErrorCode::registry_drift,
                            "a plaintext seat key for '" + std::string(seat) + "' is in a vault whose seat keys are "
                            "wrapped",
                            std::string(seat), {}, {}, "start the server again: its open wraps every plaintext seat key");
    }
    if (!wrapped) return Status::success();
    SecretBytes plain;
    Status os = open_seat_key(seat, wrap_id_, wrap_key_, file_bytes, plain);
    file_bytes = std::move(plain);
    return os;
}

} // namespace nexus::app::vault
