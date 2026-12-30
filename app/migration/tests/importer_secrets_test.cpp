// The secrets kind (importer_secrets.cpp): v1's secrets and Claude's sign-ins into v2's vault. The stores are files v1's own
// tools wrote, with made-up keys and values (app/vault/tests/v1_store_fixture.h).
//
//   carried            the login's store, this machine's seat of it and nexus-server's, into the admin's seat and the
//                      server's; each AI's vault, and the mailbox secret credentials.json gives it, into its own; the
//                      Claude sign-in v1 uses for each account into the server's and no AI's; read back with the vault's
//                      own reader; the name two sources hold with different values has the first's, a notice each; what
//                      cannot be carried is a notice; the vendors' login files are in one AI's home, 0600
//   nowhere_else       no value and no key, as text or bytes, is in any file under --to but the vendor's own login files,
//                      in the report, the receipt, a notice or a message; the wrapping key is beside --to, not in it
//   freed_memory       this program's operator delete looks through every block freed while a run runs: no value, no key
//   running_v1         while v1 holds its store lock nothing is carried, vendor logins neither, and a notice says so
//   refusals           a file its key does not open, a store with no key, several seats and none this machine's, an AI whose
//                      name no seat can have, a wrapping key that would go in v1's directory or the keychain: refused by
//                      name before --to is made, no value in the message
//   no_server_key      without v1's server's own key, a bot's token comes from this machine's seat, a mailbox's does not
//   damaged_store      a store whose last value is damaged: the values opened before it are not in freed memory either
//   renewals           a verified sign-in is carried with v1's journal at rest, absent or cut before its record, and not
//                      with any other: a notice says what to do
//   odd_login          a vendor login that is a link, empty or too long is a notice, and the rest is carried
//   release_sees       the release is refused once a secret file, v1's or the login's, was written again at the same length,
//                      and reads none of them; and for an import made while v1 ran
//   v1_untouched       v1's directories are byte for byte as they were
#include "../importer.h"
#include "../importer_gate.h"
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
    } else {
        // The fixture's own copies go: a block of the run can lie where one was, and hold it still beyond what it wrote.
        volatile unsigned char* gone = static_cast<unsigned char*>(p);
        for (std::size_t i = *reinterpret_cast<std::size_t*>(raw); i > 0; --i) gone[i - 1] = 0;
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
constexpr const char* kVerified = fx::kVerifiedSignIn;
constexpr const char* kUnusedOauth = "made-up-unused-oauth-token-0010";
constexpr const char* kCodexLogin = "{\"tokens\":\"made-up-codex-login-0008\"}";

std::string classic_key(const char* hex) { return fx::key_file_text(hex, false); }

// v1's renewal journal of an account, as nexus-claude-auth write_journal leaves it.
void put_journal(const std::string& v1, const std::string& account, const std::string& phase) {
    put(v1 + "/accounts/" + account + "/.verified-claude-renew/config/.credentials.json", "{}");
    put(v1 + "/accounts/" + account + "/.verified-claude-renew/source.json",
        "{\"version\":2,\"sha256\":\"" + std::string(64, 'a') + "\",\"phase\":" + phase + "}");
}

// The login's store: v1's nova-secrets home under the home, with this machine's seat and v1's server's.
void make_login(const std::string& home) {
    const std::string dir = home + "/.config/nova-secrets";
    put(dir + "/" + fx::kStoreSeat + ".key", fx::key_file_text(fx::kStoreSeatKeyHex, true));
    put(dir + "/recovery.key", fx::key_file_text(fx::kStoreRecoveryKeyHex, true));
    put(dir + "/store/" + fx::kStoreSeat + ".yaml", fx::kStoreFile);
    put(dir + "/nexus-server.key", classic_key(fx::kOtherKeyHex));
    put(dir + "/store/nexus-server.yaml", fx::kOtherFile);
}

void make_vault(const std::string& v1, const std::string& slot, const char* key_hex, const char* file) {
    const std::string dir = v1 + "/vault/" + slot + "/.config/nova-secrets";
    put(dir + "/owner.key", classic_key(key_hex));
    put(dir + "/store/owner.yaml", file);
}

// alder is admin, on two Claude accounts, the second with an email; birch on a Codex account and the second Claude account,
// with a mailbox.
void make_v1(const std::string& v1) {
    put(v1 + "/nexus-config/accounts.json",
        "{\"version\":3,\"owner\":\"casey\",\"accounts\":[{\"name\":\"acct-north\",\"provider\":\"claude\"},"
        "{\"name\":\"acct-south\",\"provider\":\"claude\",\"email\":\"casey@mail.example\"},{\"name\":\"codex-main\",\"provider\":\"codex\"}]}\n");
    put(v1 + "/nexus-config/ais.json",
        "{\"version\":2,\"ais\":[{\"name\":\"alder\",\"accounts\":[\"acct-north\",\"acct-south\"],\"admin\":true},"
        "{\"name\":\"birch\",\"accounts\":[\"codex-main\",\"acct-south\"]}]}\n");
    put(v1 + "/nexus-config/credentials.json",
        "{\"mail\":{\"birch-box\":{\"address\":\"birch@mail.example\",\"secret\":\"MOX_BIRCH\",\"host\":\"mail.example\"}},"
        "\"discord\":{\"birch-bot\":{\"bot\":\"birch\",\"secret\":\"DISCORD_BIRCH\"}},"
        "\"bsky\":{\"birch-sky\":{\"handle\":\"birch.example\",\"secret\":\"BEAN_TOKEN\"}},"
        "\"ais\":{\"birch\":{\"mail\":\"birch-box\",\"discord\":\"birch-bot\",\"bsky\":\"birch-sky\"},\"gone\":{\"mail\":\"birch-box\"}}}\n");
    fs::create_directories(v1 + "/store");
    // birch's first account holds BEAN_TOKEN; its second another value of it, and PEA_TOKEN.
    make_vault(v1, "birch/codex-main", fx::kClassicKeyHex, fx::kClassicFile);
    make_vault(v1, "birch/acct-south", fx::kOtherKeyHex, fx::kOtherFile);
    make_vault(v1, "alder/acct-north", fx::kClassicKeyHex, fx::kClassicFile);
    make_vault(v1, "gone/acct-north", fx::kClassicKeyHex, fx::kClassicFile);
    put(v1 + "/accounts/acct-north/oauth-token", std::string(kOauth) + "\n");
    put(v1 + "/accounts/acct-south/verified-claude.json", kVerified);
    put(v1 + "/accounts/acct-south/oauth-token", std::string(kUnusedOauth) + "\n");
    put_journal(v1, "acct-south", "\"guard\"");
    put(v1 + "/accounts/acct-south/.verified-claude-renew/source.json", fx::kVerifiedJournalAtRest);
    put(v1 + "/accounts/acct-south/verified-claude.lock", "");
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
    for (const char* v : {fx::kGardenToken, fx::kFencePassword, fx::kBeanToken, fx::kOtherBeanToken, fx::kPeaToken, fx::kMailboxPassword, fx::kBotToken, kOauth, kUnusedOauth,
                          "made-up-access-0006", "made-up-refresh-0007", "made-up-codex-login-0008"}) {
        add_needle(v, std::strlen(v));
    }
    // A new seat's own key file (vault_format.cpp encode_private_identity): the start of its line with the seed.
    add_needle("\nNXKEY-SECRET-V2-", 17);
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
    check(tally != nullptr && tally->count == 17, "seventeen values carried (" + std::to_string(tally ? tally->count : 0) + ")");

    const auto alder = seat(to, "alder"), birch = seat(to, "birch");
    auto server = seat(to, "server");
    check(alder.size() == 6 && alder.at("GARDEN_TOKEN") == fx::kGardenToken && alder.at("FENCE_PASSWORD") == fx::kFencePassword &&
              alder.at("SHED_KEY") == fx::shed_key() && alder.at("PEA_TOKEN") == fx::kPeaToken &&
              alder.at("BEAN_TOKEN") == fx::kOtherBeanToken,
          "the admin's seat has both seats of the login's store, whose value goes before its own vault's");
    check(noticed(rep, "BEAN_TOKEN for alder has two values: the one of the login's store's seat nexus-server is carried, the one "
                       "of vault/alder/acct-north is not"),
          "which is a notice too");
    check(server.size() == 8 && server[canonical_vault_secret_name("acct-north", "oauth-token")] == kOauth &&
              server[canonical_vault_secret_name("acct-south", "verified-claude.json")] == kVerified,
          "the server's has them too, and the Claude sign-ins, each without its newline, in no AI's seat");
    for (const auto& [name, value] : alder) check(server[name] == value, name + " is in the server's seat");
    check(noticed(rep, "acct-south: v1 does not use its oauth-token"), "a token v1 no longer uses is a notice");
    check(noticed(rep, "birch's discord entry names no secret of that kind") && !noticed(rep, "DISCORD_BIRCH"),
          "as is a bot with no secret, the text in its place not repeated");
    check(noticed(rep, "birch's bsky entry names no secret of that kind"), "and an entry that names another kind of secret");
    check(!noticed(rep, "acct-south: a renewal") && !noticed(rep, "acct-south is not signed in"),
          "a sign-in with v1's journal at rest beside it is carried with nothing to say");
    check(noticed(rep, "wrapping key is in " + to + "-vault-wrap"), "and where the wrapping key is");
    check(birch.size() == 3 && birch.at("MOX_BIRCH") == fx::kMailboxPassword && birch.at("BEAN_TOKEN") == fx::kBeanToken && birch.at("PEA_TOKEN") == fx::kPeaToken,
          "birch's seat has its mailbox's secret and its two vaults, the first account's value of the name both have");
    check(noticed(rep, "BEAN_TOKEN for birch has two values: the one of vault/birch/codex-main is carried, the one of "
                       "vault/birch/acct-south is not"),
          "which a notice says: the AI, the name, both accounts and which was kept");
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
        hashed = hashed || (secret && r.sha256 != "-" && r.sha256 != kV1Absent &&
                            r.rel_path.back() != '/');  // a directory's: of the names in it
    }
    check(!hashed, "the receipt has no hash of a file that holds a secret");
    check(tree_hash(v1) == v1_before && tree_hash(home + "/.config") == login_before, "v1 is byte for byte as it was");
}

// The login's store goes to every AI that is admin, and to the server whether one is or not.
void admins() {
    TempDir t;
    int n = 0;
    const auto with = [&](const std::string& ais, const std::function<void(const std::string&, const ImportReport&)>& look) {
        const std::string home = t.path + "/home" + std::to_string(++n), v1 = home + "/v1", to = home + "/v2";
        make_v1(v1);
        make_login(home);
        put(v1 + "/nexus-config/ais.json", ais);
        ImportReport rep;
        const Status st = import(v1, home, to, rep);
        check(st.ok(), "the import succeeds: " + st.message);
        const auto server = seat(to, "server");
        check(server.count("GARDEN_TOKEN") == 1 && server.count("FENCE_PASSWORD") == 1 && server.count("SHED_KEY") == 1, "the server's seat has the store");
        check(seat(to, "birch").at("MOX_BIRCH") == fx::kMailboxPassword, "birch has its mailbox's secret");
        look(to, rep);
    };
    with("{\"version\":2,\"ais\":[{\"name\":\"alder\",\"accounts\":[\"acct-north\"],\"admin\":true},"
         "{\"name\":\"birch\",\"accounts\":[\"codex-main\"],\"admin\":true}]}\n",
         [&](const std::string& to, const ImportReport&) {
             for (const char* who : {"alder", "birch"}) {
                 const auto s = seat(to, who);
                 check(s.count("GARDEN_TOKEN") == 1 && s.count("SHED_KEY") == 1, std::string(who) + " is admin and has the store");
             }
         });
    with("{\"version\":2,\"ais\":[{\"name\":\"alder\",\"accounts\":[\"acct-north\"]},{\"name\":\"birch\",\"accounts\":[\"codex-main\"]}]}\n",
         [&](const std::string& to, const ImportReport& rep) {
             check(seat(to, "birch").count("GARDEN_TOKEN") == 0 && noticed(rep, "no AI is admin"), "no AI has the store when none is admin, and it is said");
         });
}

// Each secret credentials.json names for a call of an AI's is in the vault where v2 looks: said by the import and before it, with v1
// running, by names alone.
void names_of_credentials() {
    TempDir t;
    const std::string home = t.path + "/home", v1 = home + "/v1";
    make_v1(v1);
    make_login(home);
    const auto with = [&](const std::string& text, const std::string& want, const std::string& never = std::string()) {
        put(v1 + "/nexus-config/credentials.json", text);
        const std::string before = tree_hash(home);
        std::vector<std::string> lines;
        const Status st = check_secret_names(v1, home, lines);
        std::string said;
        for (const auto& line : lines) said += line + "\n";
        check(st.ok() && said == want, "before the import: " + st.message + said);
        check(tree_hash(home) == before, "nothing is written");
        ImportReport rep;
        static int n = 0;
        const Status in = import(v1, home, t.path + "/v2-" + std::to_string(++n), rep);
        check(in.ok() && (want.empty() ? !noticed(rep, "credentials.json names") : noticed(rep, want.substr(0, want.find('\n')))), "the import: " + in.message);
        check(never.empty() || (said.find(never) == std::string::npos && !noticed(rep, never)), "what may be a secret is not repeated");
    };
    const std::string tables = "{\"logins\":{\"team\":{\"account\":\"team\",\"secret\":\"GARDEN_TOKEN\"},\"lost\":{\"account\":\"lost\",\"secret\":\"LOST_TOKEN\"},"
                               "\"odd\":{\"account\":\"odd\",\"secret\":\"ghp_madeUp0123\"}},"
                               "\"identities\":{\"fleet\":{\"secret\":\"SHED_KEY\"},\"old\":{\"secret\":\"OLD_KEY\"}},";
    const std::string after = ", which no store of v1's server has: v1 already refuses what needs it\n";
    with(tables + "\"default\":{\"github\":\"team\",\"ssh\":[\"fleet\"]}}", "");
    with(tables + "\"default\":{\"github\":\"lost\",\"ssh\":[\"fleet\"]},\"ais\":{\"birch\":{\"ssh\":[\"old\"]}}}",
         "nexus-config/credentials.json names LOST_TOKEN for alder, birch (GitHub login lost)" + after +
             "nexus-config/credentials.json names OLD_KEY for birch (ssh identity old)" + after);
    with(tables + "\"default\":{\"github\":\"team\"},\"ais\":{\"birch\":{\"github\":\"odd\"}}}",
         "nexus-config/credentials.json names what stands there for a secret's name (not repeated) for birch (GitHub login odd)" + after, "ghp_");

    // A mailbox, a bot and an account whose secret v1 lacks are said before the import too.
    put(v1 + "/nexus-config/credentials.json",
        "{\"mail\":{\"box\":{\"secret\":\"MOX_LOST\"}},\"discord\":{\"bot\":{\"secret\":\"DISCORD_LOST\"}},\"bsky\":{\"sky\":{\"secret\":\"BSKY_LOST\"}},"
        "\"ais\":{\"birch\":{\"mail\":\"box\",\"discord\":\"bot\",\"bsky\":\"sky\"}}}");
    std::vector<std::string> lacking;
    const Status none_there = check_secret_names(v1, home, lacking);
    check(none_there.ok() && lacking.size() == 3, "three services without a secret in v1: " + std::to_string(lacking.size()) + none_there.message);
    for (const char* service : {"mail", "discord", "bsky"}) {
        check(std::any_of(lacking.begin(), lacking.end(), [&](const std::string& l) { return l.find(std::string("birch's ") + service + " entry") == 0; }),
              std::string(service) + " is named with its AI");
    }

    // One v1 has and the vault would not.
    std::vector<std::string> lines;
    const std::vector<CredentialName> names = {{"alder", "GitHub login team", "GARDEN_TOKEN", "server", true},
                                               {"birch", "GitHub login team", "GARDEN_TOKEN", "server", true},
                                               {"birch", "its mail entry", "MOX_BIRCH", "birch", true},
                                               {"birch", "ssh identity old", "OLD_KEY", "server", false}};
    Status st = credential_names_there(names, [](const std::string& seat, const std::string& name) { return seat == "birch" || name == "OLD_KEY"; }, lines);
    check(st.code == StatusCode::Refused && lines.empty() && st.message.find("GARDEN_TOKEN for alder, birch (GitHub login team)") != std::string::npos &&
              st.message.find("MOX_BIRCH") == std::string::npos,
          "the import lost it: its name and its AIs: " + st.message);
    st = credential_names_there(names, [](const std::string& seat, const std::string&) { return seat == "server"; }, lines);
    check(st.code == StatusCode::Refused && st.message.find("MOX_BIRCH for birch") != std::string::npos, "in another seat than its AI's: " + st.message);

    put(v1 + "/nexus-config/credentials.json", "{\"logins\":");
    st = check_secret_names(v1, home, lines);
    ImportReport none;
    check(st.code == StatusCode::Refused && st.message.find("credentials.json does not parse") != std::string::npos && !import(v1, home, t.path + "/v2-none", none).ok(),
          "one that does not parse refuses: " + st.message);
    put(v1 + "/nexus-config/credentials.json", "{}");

    // A store that does not open is found before v1 is ended, too.
    put(home + "/.config/nova-secrets/nexus-server.key", classic_key(fx::kClassicKeyHex));
    st = check_secret_names(v1, home, lines);
    check(st.code == StatusCode::Refused && st.message.find("nexus-server.yaml does not open") != std::string::npos, "a store with another key: " + st.message);
}

// A trial of a v1 that is stopped, with all it takes to carry its secrets: none is, there is no vault and no wrapping key, v1's lock is not
// taken, and it is not released.
void trial() {
    TempDir t;
    const std::string home = t.path + "/home", v1 = home + "/v1", to = home + "/v2";
    make_v1(v1);
    make_login(home);
    struct Locks final : ImportObserver {
        std::string v1;
        bool held = false;
        void on_step(std::string_view, std::string_view) override {
            const int fd = ::open((v1 + "/store").c_str(), O_RDONLY | O_DIRECTORY);
            held = held || fd < 0 || ::flock(fd, LOCK_EX | LOCK_NB) != 0;
            if (fd >= 0) ::close(fd);
        }
    } locks;
    locks.v1 = v1;
    ImportOptions o;
    o.from = v1;
    o.to = to;
    o.home_dir = home;
    o.trial = true;
    o.observer = &locks;
    ImportReport rep;
    const Status st = run_import(o, rep);
    check(st.ok() && !rep.stopped && !locks.held, "a trial of a v1 that is down, and its lock is free all the while: " + st.message);
    check(tally_of(rep) != nullptr && tally_of(rep)->count == 0 && !fs::exists(to + "/vault") && !fs::exists(to + "-vault-wrap") && !fs::exists(to + "/harness") &&
              !fs::exists(to + "/migration/login-seeded"),
          "no secret, no login and no vault");
    GateOptions g;
    g.from = v1;
    g.to = to;
    GateReport gate;
    check(!release_v1_gate(g, gate).ok(), "it is not released");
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
    // One AI's vault v1 cannot open either: said by whose it is, and everything else comes.
    const auto without = [&](const std::function<void(const std::string&, const std::string&)>& change, const std::string& says,
                             const std::string& what) {
        const std::string home = t.path + "/home" + std::to_string(++n), v1 = home + "/v1", to = home + "/v2";
        make_v1(v1);
        make_login(home);
        change(home, v1);
        ImportReport rep;
        const Status st = import(v1, home, to, rep);
        const auto said = std::find_if(rep.notices.begin(), rep.notices.end(), [&](const auto& line) {
            return line.second.find(std::string(kCameWithout) + "birch's secrets for codex-main") == 0 && line.second.find(says) != std::string::npos;
        });
        check(st.ok() && said != rep.notices.end() && !holds_a_needle(said->second), what + " is said: " + st.message);
        check(st.ok() && !seat(to, "alder").empty(), what + ": the other secrets are there");
    };
    const std::string slot = "/vault/birch/codex-main/.config/nova-secrets";
    without([&](const std::string&, const std::string& v1) { put(v1 + slot + "/owner.key", classic_key(fx::kOtherKeyHex)); },
            "vault/birch/codex-main/.config/nova-secrets/store/owner.yaml does not open", "another key");
    without([&](const std::string&, const std::string& v1) { fs::remove(v1 + slot + "/owner.key"); }, "its key", "no key");
    without([&](const std::string&, const std::string& v1) {
                std::string doc = fx::kClassicFile;
                doc[doc.find("data:") + 6] = doc[doc.find("data:") + 6] == 'A' ? 'B' : 'A';
                put(v1 + slot + "/store/owner.yaml", doc);
            },
            "does not open", "a changed file");
    refused([&](const std::string& home, const std::string&) {
                put(home + "/.config/nova-secrets/no-such-machine-b.key", classic_key(fx::kOtherKeyHex));
            },
            "keys of 2 seats", "two seats besides the server's, neither this machine's");
    const auto renamed = [](const std::string& v1, const std::string& name) {
        std::string ais = slurp(v1 + "/nexus-config/ais.json");
        ais.replace(ais.find("birch"), 5, name);
        put(v1 + "/nexus-config/ais.json", ais);
    };
    for (const char* name : {"bir.ch", "Server", "ALDER"}) {
        refused([&](const std::string&, const std::string& v1) { renamed(v1, name); }, "cannot have a seat",
                std::string("an AI named ") + name);
    }
    refused([&](const std::string&, const std::string& v1) { ::setenv("NEXUS_VAULT_WRAP_DIR", (v1 + "/keys").c_str(), 1); },
            "would be written in v1's directory", "a wrapping key inside v1");
    ::unsetenv("NEXUS_VAULT_WRAP_DIR");
    refused([&](const std::string&, const std::string&) { ::setenv("NEXUS_VAULT_WRAP", "keychain", 1); },
#if defined(__APPLE__)
            "asks for the keychain, which the import cannot reach", "the keychain");     // there is one, for the vault alone
#else
            "the vault's wrapping key", "the keychain");
#endif
    ::unsetenv("NEXUS_VAULT_WRAP");
    without([&](const std::string&, const std::string& v1) {
                fs::remove(v1 + slot + "/owner.key");
                fs::create_symlink(v1 + "/vault/alder/acct-north/.config/nova-secrets/owner.key", v1 + slot + "/owner.key");
            },
            "symbolic link", "a key that is a link");
}

void no_server_key() {
    TempDir t;
    const std::string home = t.path + "/home", v1 = home + "/v1", to = home + "/v2";
    make_v1(v1);
    put(home + "/.config/nova-secrets/only-seat.key", classic_key(fx::kOtherKeyHex));
    put(home + "/.config/nova-secrets/store/only-seat.yaml", fx::kBotFile);
    fs::remove_all(v1 + "/vault");
    ImportReport rep;
    const Status st = import(v1, home, to, rep);
    check(st.ok(), "the import succeeds: " + st.message);
    const auto birch = seat(to, "birch");
    check(birch.size() == 1 && birch.count("DISCORD_BIRCH") == 1 && birch.at("DISCORD_BIRCH") == fx::kBotToken,
          "with no nexus-server key, a bot's token is this machine's seat's, and a mailbox's password is not");
    check(noticed(rep, "birch's mail entry names no secret of that kind"), "which is a notice");
}

void damaged_store() {
    TempDir t;
    const std::string home = t.path + "/home", v1 = home + "/v1", to = home + "/v2";
    make_v1(v1);
    make_login(home);
    std::string doc = fx::kStoreFile;  // FENCE_PASSWORD, GARDEN_TOKEN, SHED_KEY: the last one's sealed text changed
    const std::size_t at = doc.find("data:", doc.find("SHED_KEY:")) + 5;
    doc[at] = doc[at] == 'A' ? 'B' : 'A';
    put(home + "/.config/nova-secrets/store/" + fx::kStoreSeat + ".yaml", doc);
    g_freed_copies = 0;
    g_scan = true;
    ImportReport rep;
    const Status st = import(v1, home, to, rep);
    g_scan = false;
    check(st.code == StatusCode::Refused && st.message.find("does not open") != std::string::npos, "refused: " + st.message);
    check(g_freed_copies == 0, "no value of a store that fails part way in freed memory (needle " +
                                   std::to_string(g_freed_which.load()) + ")");
}

void renewals() {
    TempDir t;
    int n = 0;
    const std::string name = canonical_vault_secret_name("acct-south", "verified-claude.json");
    const auto carried_with = [&](const std::string& what, const std::function<void(const std::string&)>& journal, bool good) {
        const std::string home = t.path + "/home" + std::to_string(++n), v1 = home + "/v1", to = home + "/v2";
        make_v1(v1);
        const std::string dir = v1 + "/accounts/acct-south/.verified-claude-renew";
        fs::remove_all(dir);
        journal(v1);
        ImportReport rep;
        const Status st = import(v1, {}, to, rep);
        check(st.ok(), what + ": the import succeeds: " + st.message);
        check((seat(to, "server").count(name) == 1) == good, what + (good ? ": carried" : ": not carried"));
        check(noticed(rep, "acct-south: a renewal of its Claude sign-in did not finish") == !good, what + ": the notice");
        check(noticed(rep, "no --home was given"), "nor the login's store with no --home, a notice too");
    };
    carried_with("no journal", [](const std::string&) {}, true);
    carried_with("a journal cut before its record", [](const std::string& v1) {
        fs::create_directories(v1 + "/accounts/acct-south/.verified-claude-renew");
    }, true);
    carried_with("a guard", [](const std::string& v1) { put_journal(v1, "acct-south", "\"guard\""); }, true);
    for (const char* phase : {"\"sending\"", "\"resending\"", "\"revoked\"", "null"}) {
        carried_with(std::string("phase ") + phase, [&](const std::string& v1) { put_journal(v1, "acct-south", phase); }, false);
    }
    carried_with("a record that does not parse", [](const std::string& v1) {
        put(v1 + "/accounts/acct-south/.verified-claude-renew/source.json", "{");
    }, false);
}

void odd_login() {
    TempDir t;
    int n = 0;
    const auto odd = [&](const std::string& what, const std::function<void(const std::string&)>& change) {
        const std::string home = t.path + "/home" + std::to_string(++n), v1 = home + "/v1", to = home + "/v2";
        make_v1(v1);
        const std::string login = v1 + "/harness/codex/codex-main/.codex/auth.json";
        fs::remove(login);
        change(login);
        ImportReport rep;
        const Status st = import(v1, {}, to, rep);
        check(st.ok() && noticed(rep, "account codex-main: its sign-in is not carried, sign in on v2") &&
                  !fs::exists(to + "/harness") && !fs::exists(to + "/migration/login-seeded") && seat(to, "birch").size() == 3,
              what + ": a notice, and the rest is carried: " + st.message);
    };
    odd("a link", [&](const std::string& login) { fs::create_symlink(t.path, login); });
    odd("an empty file", [](const std::string& login) { put(login, ""); });
    if (::geteuid() != 0) {
        odd("one that may not be read", [](const std::string& login) {
            put(login, kCodexLogin);
            ::chmod(login.c_str(), 0);
        });
    }
    odd("too long a file", [](const std::string& login) { put(login, std::string(1024 * 1024 + 1, 'x')); });
}

void release_sees() {
    TempDir t;
    const std::string home = t.path + "/home", v1 = home + "/v1";
    make_v1(v1);
    make_login(home);
    int n = 0;
    const auto fresh = [&] {
        const std::string to = home + "/v2-" + std::to_string(++n);
        ImportReport rep;
        const Status st = import(v1, home, to, rep);
        check(st.ok(), "the import succeeds: " + st.message);
        return to;
    };
    const auto release = [&](const std::string& to) {
        GateOptions g;
        g.from = v1;
        g.to = to;
        GateReport rep;
        g_freed_copies = 0;
        g_scan = true;
        const Status st = release_v1_gate(g, rep);
        g_scan = false;
        check(g_freed_copies == 0, "the release leaves nothing of a secret in freed memory");
        return st;
    };
    for (const std::string& path : {v1 + "/accounts/acct-north/oauth-token", v1 + "/harness/codex/codex-main/.codex/auth.json",
                                    home + "/.config/nova-secrets/store/nexus-server.yaml"}) {
        const std::string to = fresh();
        const std::string was = slurp(path);
        std::string other = was;
        other[other.size() / 2] = other[other.size() / 2] == 'x' ? 'y' : 'x';
        put(path, other);
        const Status st = release(to);
        check(st.code == StatusCode::Refused && st.message.find("is not what this import read") != std::string::npos,
              path + " written again at the same length: " + st.message);
        put(path, was);
    }
    for (const std::string& path : {home + "/.config/nova-secrets/store/nexus-server.grants.yaml",
                                    home + "/.config/nova-secrets/other.key", v1 + "/vault/alder/acct-south/made-later"}) {
        const std::string to = fresh();
        put(path, "made up\n");
        const Status st = release(to);
        check(st.code == StatusCode::Refused && st.message.find("is not what this import read") != std::string::npos,
              path + " made after the import: " + st.message);
        fs::remove(path);
        fs::remove(v1 + "/vault/alder/acct-south");
    }
    {
        const std::string path = v1 + "/nexus-config/credentials.json", was = slurp(path);
        fs::remove(path);
        const std::string to = fresh();
        put(path, was);
        const Status st = release(to);
        check(st.code == StatusCode::Refused && st.message.find("credentials.json is not what this import read") != std::string::npos,
              "credentials.json made after the import: " + st.message);
    }
    {
        const std::string to = home + "/v2-no-home";
        ImportReport rep;
        check(import(v1, {}, to, rep).ok(), "an import with no --home succeeds");
        const Status st = release(to);
        check(st.code == StatusCode::Refused && st.message.find("made without --home") != std::string::npos,
              "and is not released: " + st.message);
    }
    // credentials.json that another login could have written: v1 takes none of it, so nobody gets a secret by it, and the import
    // is released all the same.
    const std::string names = v1 + "/nexus-config/credentials.json";
    fs::rename(v1 + "/vault/birch/acct-south", home + "/set-aside");  // this vault of its own has the secret as well
    check(seat(fresh(), "birch").count("MOX_BIRCH") == 1, "birch gets its mailbox's secret by its own login's file");
    check(::chmod(names.c_str(), 0664) == 0, "chmod");
    const std::string open_names = fresh();
    check(seat(open_names, "birch").count("MOX_BIRCH") == 0, "birch gets no mailbox secret by a file another login could write");
    const Status as_read = release(open_names);
    check(as_read.ok(), "and that import is released: " + as_read.message);
    check(::chmod(names.c_str(), 0600) == 0, "chmod");
    fs::rename(home + "/set-aside", v1 + "/vault/birch/acct-south");
    const std::string whole = fresh();
    const int fd = ::open((v1 + "/store").c_str(), O_RDONLY | O_DIRECTORY);
    check(fd >= 0 && ::flock(fd, LOCK_EX | LOCK_NB) == 0, "a stand-in v1 holds its store lock");
    const std::string part = fresh();
    ::close(fd);
    const Status st = release(part);
    check(st.code == StatusCode::Refused && st.message.find("made while v1 ran") != std::string::npos,
          "an import made while v1 ran is not released: " + st.message);
    const Status done = release(whole);  // this v1 has no sessions, so there is no store to release
    check(done.message.find("is not what this import read") == std::string::npos &&
              done.message.find("made while v1 ran") == std::string::npos,
          "one with nothing changed gets past both: " + done.message);
    check(done.ok(), "and is released: " + done.message);
}

}  // namespace

int main() {
    carried();
    admins();
    names_of_credentials();
    trial();
    running_v1();
    refusals();
    no_server_key();
    damaged_store();
    renewals();
    odd_login();
    release_sees();
    if (failures != 0) {
        std::fprintf(stderr, "app_migration_importer_secrets_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("app_migration_importer_secrets_test: all checks passed\n");
    return 0;
}
