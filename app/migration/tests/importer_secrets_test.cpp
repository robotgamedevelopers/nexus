// The secrets kind (importer_secrets.cpp): v1's secrets and Claude's sign-ins into v2's vault. The stores are files v1's own
// tools wrote, with made-up keys and values (app/vault/tests/v1_store_fixture.h).
//
//   carried            the login's store into the admin's seat, each AI's vault into its own, each Claude account's sign-in
//                      into its first holder's; read back with the vault's own reader; the name two sources hold with
//                      different values is the login's (admin) or the first account's, a notice each; what cannot be
//                      carried is a notice; the vendors' login files are in one AI's home, 0600
//   nowhere_else       no value and no key, as text or bytes, is in any file under --to but the vendor's own login files,
//                      in the report, the receipt, a notice or a message; the wrapping key is beside --to, not in it
//   freed_memory       this program's operator delete looks through every block freed while a run runs: no value, no key
//   running_v1         while v1 holds its store lock nothing is carried, vendor logins neither, and a notice says so
//   refusals           a file its key does not open, a store with no key, several seats and none this machine's: refused by
//                      name before --to is made, no value in the message
//   cut_renewal        a verified Claude sign-in whose renewal was cut is not carried; a notice says to sign in again
//   v1_untouched       v1's directories are byte for byte as they were
#include "../importer.h"
#include "../v1_json.h"
#include "../v1_parsers.h"
#include "importer_v1_fixture.h"

#include "../../vault/tests/v1_store_fixture.h"
#include "nexus/vault/vault.h"
#include "nexus/vault/wrap.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <new>
#include <sstream>
#include <string>
#include <vector>

#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

// ---- The freed-memory scan (as app/tests/engine_claude_token_test.cpp's) ----
//
// The needles are kept in static arrays filled before the scan starts, never on the heap: the scan cannot find itself.
namespace {
struct Needle {
    unsigned char bytes[96];
    std::size_t size;
};
Needle g_needles[24];
std::size_t g_needle_count = 0;
std::atomic<bool> g_scan{false};
std::atomic<unsigned> g_freed_copies{0};
std::atomic<unsigned> g_freed_which{0};
constexpr std::size_t kHeader = alignof(std::max_align_t) > sizeof(std::size_t) ? alignof(std::max_align_t) : sizeof(std::size_t);

void scan_block(const unsigned char* p, std::size_t size) {
    for (std::size_t n = 0; n < g_needle_count; ++n) {
        const Needle& needle = g_needles[n];
        for (std::size_t i = 0; i + needle.size <= size; ++i) {
            if (p[i] == needle.bytes[0] && std::memcmp(p + i, needle.bytes, needle.size) == 0) {
                g_freed_copies.fetch_add(1, std::memory_order_relaxed);
                g_freed_which.store(static_cast<unsigned>(n) + 1, std::memory_order_relaxed);
                break;
            }
        }
    }
}
}  // namespace

#if defined(__GNUC__) || defined(__clang__)
#define NEXUS_TEST_NOINLINE __attribute__((noinline))
#else
#define NEXUS_TEST_NOINLINE
#endif
NEXUS_TEST_NOINLINE void* operator new(std::size_t size) {
    void* raw = std::malloc(size + kHeader);
    if (raw == nullptr) throw std::bad_alloc();
    *static_cast<std::size_t*>(raw) = size;
    return static_cast<unsigned char*>(raw) + kHeader;
}
NEXUS_TEST_NOINLINE void operator delete(void* p) noexcept {
    if (p == nullptr) return;
    unsigned char* raw = static_cast<unsigned char*>(p) - kHeader;
    if (g_scan.load(std::memory_order_relaxed)) {
        scan_block(static_cast<unsigned char*>(p), *reinterpret_cast<std::size_t*>(raw));
    }
    std::free(raw);
}
NEXUS_TEST_NOINLINE void operator delete(void* p, std::size_t) noexcept { ::operator delete(p); }
NEXUS_TEST_NOINLINE void* operator new[](std::size_t size) { return ::operator new(size); }
NEXUS_TEST_NOINLINE void operator delete[](void* p) noexcept { ::operator delete(p); }
NEXUS_TEST_NOINLINE void operator delete[](void* p, std::size_t) noexcept { ::operator delete(p); }
NEXUS_TEST_NOINLINE void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    try {
        return ::operator new(size);
    } catch (...) {
        return nullptr;
    }
}
NEXUS_TEST_NOINLINE void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
    return ::operator new(size, std::nothrow);
}
NEXUS_TEST_NOINLINE void operator delete(void* p, const std::nothrow_t&) noexcept { ::operator delete(p); }
NEXUS_TEST_NOINLINE void operator delete[](void* p, const std::nothrow_t&) noexcept { ::operator delete(p); }

namespace fs = std::filesystem;
using namespace nexus::app::migration;
namespace vlt = nexus::app::vault;
namespace fx = nexus::app::vault::testing;

namespace {

int failures = 0;

void check(bool cond, const std::string& what) {
    if (!cond) {
        std::fprintf(stderr, "CHECK failed: %s\n", what.c_str());
        ++failures;
    }
}

struct TempDir {
    std::string path;
    TempDir() {
        std::string tmpl = (fs::current_path() / "secrets-XXXXXX").string();
        if (char* made = ::mkdtemp(tmpl.data())) path = made;
        char buf[PATH_MAX];
        if (!path.empty() && ::realpath(path.c_str(), buf) != nullptr) path = buf;
    }
    ~TempDir() {
        std::error_code ec;
        if (!path.empty()) fs::remove_all(path, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

void put(const std::string& path, const std::string& bytes) {
    fs::create_directories(fs::path(path).parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << bytes;
    out.close();
    ::chmod(path.c_str(), 0600);
}

std::string slurp(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

std::string tree_hash(const std::string& root) {
    std::vector<std::string> lines;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(root, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const std::string p = it->path().string();
        lines.push_back(p + (it->is_regular_file() ? " " + sha256_hex_str(slurp(p)) : std::string()));
    }
    std::sort(lines.begin(), lines.end());
    std::string all;
    for (const auto& l : lines) all += l + "\n";
    return all;
}

constexpr const char* kOauth = "made-up-claude-oauth-token-0005";
constexpr const char* kVerified = "{\"accessToken\":\"made-up-access-0006\",\"refreshToken\":\"made-up-refresh-0007\"}";
constexpr const char* kCodexLogin = "{\"tokens\":\"made-up-codex-login-0008\"}";

std::string classic_key(const char* hex) { return fx::key_file_text(hex, false); }

// The login's store: v1's nova-secrets home under the home.
void make_login(const std::string& home) {
    const std::string dir = home + "/.config/nova-secrets";
    put(dir + "/" + fx::kStoreSeat + ".key", fx::key_file_text(fx::kStoreSeatKeyHex, true));
    put(dir + "/recovery.key", fx::key_file_text(fx::kStoreRecoveryKeyHex, true));
    put(dir + "/store/" + fx::kStoreSeat + ".yaml", fx::kStoreFile);
}

void make_vault(const std::string& v1, const std::string& slot, const char* key_hex, const char* file) {
    const std::string dir = v1 + "/vault/" + slot + "/.config/nova-secrets";
    put(dir + "/owner.key", classic_key(key_hex));
    put(dir + "/store/owner.yaml", file);
}

// alder is admin, on two Claude accounts; birch on a Codex account and the second Claude account.
void make_v1(const std::string& v1) {
    put(v1 + "/nexus-config/accounts.json",
        "{\"version\":3,\"owner\":\"casey\",\"accounts\":[{\"name\":\"acct-north\",\"provider\":\"claude\"},"
        "{\"name\":\"acct-south\",\"provider\":\"claude\"},{\"name\":\"codex-main\",\"provider\":\"codex\"}]}\n");
    put(v1 + "/nexus-config/ais.json",
        "{\"version\":2,\"ais\":[{\"name\":\"alder\",\"accounts\":[\"acct-north\",\"acct-south\"],\"admin\":true},"
        "{\"name\":\"birch\",\"accounts\":[\"codex-main\",\"acct-south\"]}]}\n");
    fs::create_directories(v1 + "/store");
    // birch's first account holds BEAN_TOKEN; its second another value of it, and PEA_TOKEN.
    make_vault(v1, "birch/codex-main", fx::kClassicKeyHex, fx::kClassicFile);
    make_vault(v1, "birch/acct-south", fx::kOtherKeyHex, fx::kOtherFile);
    make_vault(v1, "alder/acct-north", fx::kClassicKeyHex, fx::kClassicFile);
    make_vault(v1, "gone/acct-north", fx::kClassicKeyHex, fx::kClassicFile);
    put(v1 + "/accounts/acct-north/oauth-token", std::string(kOauth) + "\n");
    put(v1 + "/accounts/acct-south/verified-claude.json", kVerified);
    put(v1 + "/harness/codex/codex-main/.codex/auth.json", kCodexLogin);
}

Status import(const std::string& v1, const std::string& home, const std::string& to, ImportReport& rep) {
    ImportOptions o;
    o.from = v1;
    o.to = to;
    o.home_dir = home;
    return run_import(o, rep);
}

const KindTally* tally_of(const ImportReport& rep) {
    for (const auto& [name, t] : rep.kinds) {
        if (name == "secrets") return &t;
    }
    return nullptr;
}

bool noticed(const ImportReport& rep, const std::string& text) {
    return std::any_of(rep.notices.begin(), rep.notices.end(),
                       [&](const auto& n) { return n.second.find(text) != std::string::npos; });
}

// A seat's values, read as the engine reads them.
std::map<std::string, std::string> seat(const std::string& to, const std::string& name) {
    std::map<std::string, std::string> out;
    std::shared_ptr<vlt::WrapKeyStore> wrap;
    check(vlt::make_file_server_wrap_key_store(to, wrap).ok(), "the wrapping key's store is found");
    vlt::VaultStore store(to + "/vault", wrap);
    const auto loaded = store.load();
    check(loaded.ok(), "the vault opens: " + loaded.message);
    vlt::PqIdentity id;
    vlt::VaultPayload payload;
    check(store.load_local_identity(name, id).ok() && store.load_seat_payload(name, name, id, payload, true).ok(),
          "the seat of " + name + " opens");
    for (const auto& [key, value] : payload.secrets) out[key] = std::string(value.view_utf8());
    return out;
}

void add_needle(const void* bytes, std::size_t size) {
    Needle& n = g_needles[g_needle_count++];
    n.size = std::min(size, sizeof(n.bytes));
    std::memcpy(n.bytes, bytes, n.size);
}

// Every value, and every key both as its text (without its prefix) and as its 32 bytes.
void fill_needles() {
    if (g_needle_count != 0) return;
    for (const char* v : {fx::kGardenToken, fx::kFencePassword, fx::kBeanToken, fx::kOtherBeanToken, fx::kPeaToken, kOauth,
                          "made-up-access-0006", "made-up-refresh-0007", "made-up-codex-login-0008"}) {
        add_needle(v, std::strlen(v));
    }
    for (const auto& [hex, pq] : {std::pair<const char*, bool>{fx::kStoreSeatKeyHex, true}, {fx::kClassicKeyHex, false},
                                  {fx::kOtherKeyHex, false}}) {
        std::vector<std::uint8_t> raw;
        (void)vlt::crypto::hex_decode(hex, raw);
        add_needle(raw.data(), raw.size());
        const std::string text = fx::key_file_text(hex, pq);
        const std::size_t at = text.find("AGE-SECRET-KEY-");
        add_needle(text.data() + at + 20, 40);
    }
}

bool holds_a_needle(const std::string& bytes) {
    for (std::size_t n = 0; n < g_needle_count; ++n) {
        if (bytes.find(std::string(reinterpret_cast<const char*>(g_needles[n].bytes), g_needles[n].size)) != std::string::npos) {
            return true;
        }
    }
    return false;
}

void carried() {
    TempDir t;
    const std::string home = t.path + "/home", v1 = home + "/v1", to = home + "/v2";
    make_v1(v1);
    make_login(home);
    const std::string v1_before = tree_hash(v1), login_before = tree_hash(home + "/.config");
    fill_needles();
    ImportReport rep;
    g_freed_copies = 0;
    g_scan = true;
    const Status st = import(v1, home, to, rep);
    g_scan = false;
    check(st.ok(), "the import succeeds: " + st.message);
    check(g_freed_copies == 0, "no value and no key in freed memory (" + std::to_string(g_freed_copies.load()) +
                                   " blocks, the last with needle " + std::to_string(g_freed_which.load()) + ")");
    const KindTally* tally = tally_of(rep);
    check(tally != nullptr && tally->count == 8, "eight values carried (" + std::to_string(tally ? tally->count : 0) + ")");

    const auto alder = seat(to, "alder"), birch = seat(to, "birch");
    check(alder.size() == 6 && alder.at("GARDEN_TOKEN") == fx::kGardenToken && alder.at("FENCE_PASSWORD") == fx::kFencePassword &&
              alder.at("SHED_KEY") == fx::shed_key() && alder.at("BEAN_TOKEN") == fx::kBeanToken,
          "the admin's seat has the login's store and its own vault");
    check(alder.at(canonical_vault_secret_name("acct-north", "oauth-token")) == kOauth &&
              alder.at(canonical_vault_secret_name("acct-south", "verified-claude.json")) == kVerified,
          "and the Claude sign-ins of the accounts it is the first to have, each without its newline");
    check(birch.size() == 2 && birch.at("BEAN_TOKEN") == fx::kBeanToken && birch.at("PEA_TOKEN") == fx::kPeaToken,
          "birch's seat has its two vaults, the first account's value of the name both have");
    check(noticed(rep, "BEAN_TOKEN for birch has another value in vault/birch/acct-south"), "which is a notice");
    check(noticed(rep, "vault/gone is no vault of an AI in the roster"), "as is a vault of no AI");

    const std::string login = to + "/harness/codex/birch/.codex/auth.json";
    struct stat lst{};
    check(slurp(login) == kCodexLogin && ::lstat(login.c_str(), &lst) == 0 && (lst.st_mode & 0777) == 0600,
          "the vendor's login is in its one AI's home, 0600");

    // nowhere_else
    std::error_code ec;
    for (const std::string& root : {to, to + "-vault-wrap"}) {
        for (auto it = fs::recursive_directory_iterator(root, ec); !ec && it != fs::recursive_directory_iterator();
             it.increment(ec)) {
            if (!it->is_regular_file() || it->path().string() == login) continue;
            check(!holds_a_needle(slurp(it->path().string())), "no value or key in " + it->path().string());
        }
    }
    check(fs::exists(to + "-vault-wrap"), "the wrapping key is beside --to");
    for (const auto& [kind, line] : rep.notices) check(!holds_a_needle(line), "no value in a notice of " + kind);
    bool hashed = false;
    for (const auto& r : rep.v1_reads) {
        const bool secret = r.rel_path.find("vault/") == 0 || r.rel_path.find("accounts/") == 0 ||
                            r.rel_path.find("harness/") == 0 || r.rel_path.find("home:") == 0;
        hashed = hashed || (secret && r.sha256 != "-");
    }
    check(!hashed, "the receipt has no hash of a file that holds a secret");
    check(tree_hash(v1) == v1_before && tree_hash(home + "/.config") == login_before, "v1 is byte for byte as it was");
}

void running_v1() {
    TempDir t;
    const std::string home = t.path + "/home", v1 = home + "/v1", to = home + "/v2";
    make_v1(v1);
    make_login(home);
    const int fd = ::open((v1 + "/store").c_str(), O_RDONLY | O_DIRECTORY);
    check(fd >= 0 && ::flock(fd, LOCK_EX | LOCK_NB) == 0, "a stand-in v1 holds its store lock");
    ImportReport rep;
    const Status st = import(v1, home, to, rep);
    check(st.ok(), "the import of a running v1 succeeds: " + st.message);
    check(tally_of(rep) != nullptr && tally_of(rep)->count == 0 && !fs::exists(to + "/vault") && !fs::exists(to + "/harness") &&
              !fs::exists(to + "-vault-wrap"),
          "and carries no secret and no sign-in");
    check(noticed(rep, "no secret and no sign-in is carried") && noticed(rep, "no vendor sign-in is copied"), "saying so");
    ::close(fd);
}

void refusals() {
    TempDir t;
    int n = 0;
    const auto refused = [&](const std::function<void(const std::string&, const std::string&)>& change, const std::string& says,
                             const std::string& what) {
        const std::string home = t.path + "/home" + std::to_string(++n), v1 = home + "/v1", to = home + "/v2";
        make_v1(v1);
        make_login(home);
        change(home, v1);
        ImportReport rep;
        const Status st = import(v1, home, to, rep);
        check(st.code == StatusCode::Refused && st.message.find(says) != std::string::npos && !holds_a_needle(st.message),
              what + ": " + st.message);
        check(!fs::exists(to) && !fs::exists(to + "-vault-wrap"), what + ": --to is never made");
    };
    const std::string slot = "/vault/birch/codex-main/.config/nova-secrets";
    refused([&](const std::string&, const std::string& v1) { put(v1 + slot + "/owner.key", classic_key(fx::kOtherKeyHex)); },
            "vault/birch/codex-main/.config/nova-secrets/store/owner.yaml does not open", "another key");
    refused([&](const std::string&, const std::string& v1) { fs::remove(v1 + slot + "/owner.key"); }, "its key", "no key");
    refused([&](const std::string&, const std::string& v1) {
                std::string doc = fx::kClassicFile;
                doc[doc.find("data:") + 6] = doc[doc.find("data:") + 6] == 'A' ? 'B' : 'A';
                put(v1 + slot + "/store/owner.yaml", doc);
            },
            "does not open", "a changed file");
    refused([&](const std::string& home, const std::string&) {
                put(home + "/.config/nova-secrets/no-such-machine-b.key", classic_key(fx::kOtherKeyHex));
            },
            "keys of 2 seats", "two seats, neither this machine's");
    refused([&](const std::string&, const std::string& v1) {
                fs::remove(v1 + slot + "/owner.key");
                fs::create_symlink(v1 + "/vault/alder/acct-north/.config/nova-secrets/owner.key", v1 + slot + "/owner.key");
            },
            "symbolic link", "a key that is a link");
}

void cut_renewal() {
    TempDir t;
    const std::string home = t.path + "/home", v1 = home + "/v1", to = home + "/v2";
    make_v1(v1);
    fs::create_directories(v1 + "/accounts/acct-south/.verified-claude-renew");
    ImportReport rep;
    const Status st = import(v1, {}, to, rep);
    check(st.ok(), "the import succeeds: " + st.message);
    check(seat(to, "alder").count(canonical_vault_secret_name("acct-south", "verified-claude.json")) == 0 &&
              noticed(rep, "acct-south: its Claude sign-in's renewal was cut short"),
          "a sign-in whose renewal was cut is not carried, and a notice says to sign in again");
    check(noticed(rep, "no --home was given"), "nor the login's store with no --home, a notice too");
}

}  // namespace

int main() {
    carried();
    running_v1();
    refusals();
    cut_renewal();
    if (failures != 0) {
        std::fprintf(stderr, "app_migration_importer_secrets_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("app_migration_importer_secrets_test: all checks passed\n");
    return 0;
}
