#include "secrets_cli.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>

#if !defined(_WIN32)
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "nexus/vault/format.h"
#include "nexus/vault/fs.h"
#include "nexus/vault/redactor.h"
#include "nexus/vault/vault.h"

namespace nexus::tools::secrets {

namespace fs = std::filesystem;
namespace vault = nexus::app::vault;

namespace {

constexpr const char* kUsageWhole = R"(nexus-secrets: post-quantum vault secrets handed to one command at a time.

nexus-secrets init --store <dir> [--recovery <nxpq1...>] [--pins <dir>]
  Initialize a post-quantum vault store in <dir> (must be absent or empty; parent must exist).
  Optional --recovery sets a PQ recovery recipient (classical keys refused) and --pins writes recovery.pub.

nexus-secrets seat add <seat> [<nxpq1...>] --store <dir> [--ai <name>] [--owner <glenn|patrick|unknown>] [--admin] [--server]
  Register a seat in the vault store. If no public key is given, generates a fresh PQ identity (0600).

nexus-secrets seat list --store <dir>
  List all registered seats in the vault store (never reads secret values).

nexus-secrets set <NAME> --store <dir> --as <seat> [--key <file>]
  Read one non-empty secret line (<= 65536 bytes) from stdin, encrypt into <seat>'s vault, and never echo it.

nexus-secrets names --store <dir> --as <seat> [--key <file>]
  List secret names in <seat>'s vault, one per line. Never prints secret values.

nexus-secrets exec --only NAME[,NAME] --store <dir> --as <seat> [--key <file>] -- <cmd> [args...]
  Unwrap only the named secrets, strip identity env vars, and execute <cmd> with only those secrets added.
  Exit: command's status; 125 when refused before the command ran.

nexus-secrets rekey --store <dir> --as <seat> --key <file> --new-pub <nxpq1...>
  Re-seal <seat>'s vault to a new post-quantum recipient (refuses classical/invalid recipients).

nexus-secrets mcp-call --store <dir> --as <seat> [--key <file>]
  Read one JSON vault request (action: names|seat_list|exec) from stdin and print redacted JSON result.
)";

int refuse(std::ostream& err, std::string_view verb_upper, std::string_view reason,
           std::string_view detail, int exit_code = kExitRefused) {
    err << "SECRETS " << verb_upper << " REFUSED reason=" << reason << ": " << detail << "\n";
    return exit_code;
}

std::string env_or(const std::map<std::string, std::string>& env, const std::string& key) {
    const auto it = env.find(key);
    return it == env.end() ? std::string{} : it->second;
}

std::string default_store_dir(const std::map<std::string, std::string>& env) {
    const std::string explicit_env = env_or(env, "NOVA_SECRETS_STORE");
    if (!explicit_env.empty()) return explicit_env;
    const std::string home = env_or(env, "HOME");
    if (!home.empty()) return home + "/.config/nova-secrets/store";
    return {};
}

std::string default_seat(const std::map<std::string, std::string>& env) {
    return env_or(env, "NOVA_SECRETS_SEAT");
}

std::string basename_of(const std::string& path) {
    const std::size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string json_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20u) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

// Read a regular, non-symlink key file safely (O_NOFOLLOW on POSIX) into a wiped SecretBytes buffer.
bool read_key_file_secure(const std::string& path, vault::SecretBytes& out, std::string& err_out) {
    out.clear();
    if (path.empty() || has_path_traversal(path)) {
        err_out = "invalid key file path";
        return false;
    }
#if !defined(_WIN32)
    int flags = O_RDONLY | O_CLOEXEC;
#ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
#endif
    const int fd = ::open(path.c_str(), flags);
    if (fd < 0) {
        err_out = std::string("cannot open key file: ") + std::strerror(errno);
        return false;
    }
    struct stat st{};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        ::close(fd);
        err_out = "key file is not a regular file";
        return false;
    }
    if (st.st_size <= 0 || static_cast<std::size_t>(st.st_size) > kMaxSecretValueBytes) {
        ::close(fd);
        err_out = "key file size out of range";
        return false;
    }
    std::vector<std::uint8_t> buf(static_cast<std::size_t>(st.st_size));
    std::size_t off = 0;
    while (off < buf.size()) {
        const ssize_t n = ::read(fd, buf.data() + off, buf.size() - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            vault::wipe_memory(buf.data(), buf.size());
            ::close(fd);
            err_out = std::string("read key file failed: ") + std::strerror(errno);
            return false;
        }
        if (n == 0) break;
        off += static_cast<std::size_t>(n);
    }
    ::close(fd);
    buf.resize(off);
    out.assign(buf.data(), buf.size());
    vault::wipe_memory(buf.data(), buf.size());
    return !out.empty();
#else
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) {
        err_out = "cannot open key file";
        return false;
    }
    std::string raw((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    if (raw.empty() || raw.size() > kMaxSecretValueBytes) {
        vault::wipe_memory(raw.data(), raw.size());
        err_out = "key file size out of range";
        return false;
    }
    out.assign_utf8(raw);
    vault::wipe_memory(raw.data(), raw.size());
    return true;
#endif
}

bool load_identity_for_seat(vault::VaultStore& store, const std::string& seat,
                            const std::string& key_file, vault::PqIdentity& id_out,
                            std::string& reason_out, std::string& err_out) {
    if (!key_file.empty()) {
        vault::SecretBytes raw_key;
        if (!read_key_file_secure(key_file, raw_key, err_out)) {
            reason_out = "no-key";
            return false;
        }
        const vault::Status dst = vault::decode_private_identity(raw_key.view_utf8(), id_out);
        if (!dst.ok()) {
            reason_out = "no-key";
            err_out = dst.format();
            return false;
        }
        return true;
    }
    const vault::Status lst = store.load_local_identity(seat, id_out);
    if (!lst.ok()) {
        reason_out = "no-key";
        err_out = lst.format();
        return false;
    }
    return true;
}

bool split_only_list(const std::string& csv, std::vector<std::string>& out,
                     std::string& reason_out, std::string& err_out) {
    out.clear();
    if (csv.empty()) {
        reason_out = "no-name";
        err_out = "--only requires at least one secret name";
        return false;
    }
    std::set<std::string> seen;
    std::size_t pos = 0;
    while (pos <= csv.size()) {
        const std::size_t comma = csv.find(',', pos);
        const std::string tok = (comma == std::string::npos) ? csv.substr(pos) : csv.substr(pos, comma - pos);
        if (!is_valid_env_name(tok)) {
            reason_out = "no-name";
            err_out = "invalid secret name in --only: " + tok;
            return false;
        }
        if (is_blocked_identity_env(tok)) {
            reason_out = "no-name";
            err_out = "refusing identity environment variable in --only: " + tok;
            return false;
        }
        if (!seen.insert(tok).second) {
            reason_out = "duplicate-name";
            err_out = "duplicate secret name in --only: " + tok;
            return false;
        }
        out.push_back(tok);
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
    return !out.empty();
}

// Minimal JSON string/array extractors for mcp-call requests (zero third-party JSON parser dependency).
std::string extract_json_string(std::string_view json, std::string_view key) {
    const std::string pat = "\"" + std::string(key) + "\"";
    std::size_t pos = json.find(pat);
    if (pos == std::string_view::npos) return {};
    pos = json.find(':', pos + pat.size());
    if (pos == std::string_view::npos) return {};
    ++pos;
    while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) ++pos;
    if (pos >= json.size() || json[pos] != '"') return {};
    ++pos;
    std::string out;
    while (pos < json.size() && json[pos] != '"') {
        if (json[pos] == '\\' && pos + 1 < json.size()) {
            ++pos;
            switch (json[pos]) {
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                default: out.push_back(json[pos]); break;
            }
        } else {
            out.push_back(json[pos]);
        }
        ++pos;
    }
    return out;
}

std::vector<std::string> extract_json_string_array(std::string_view json, std::string_view key) {
    std::vector<std::string> out;
    const std::string pat = "\"" + std::string(key) + "\"";
    std::size_t pos = json.find(pat);
    if (pos == std::string_view::npos) return out;
    pos = json.find('[', pos + pat.size());
    if (pos == std::string_view::npos) return out;
    ++pos;
    while (pos < json.size()) {
        while (pos < json.size() && (std::isspace(static_cast<unsigned char>(json[pos])) || json[pos] == ',')) ++pos;
        if (pos >= json.size() || json[pos] == ']') break;
        if (json[pos] != '"') break;
        ++pos;
        std::string item;
        while (pos < json.size() && json[pos] != '"') {
            if (json[pos] == '\\' && pos + 1 < json.size()) {
                ++pos;
                item.push_back(json[pos]);
            } else {
                item.push_back(json[pos]);
            }
            ++pos;
        }
        if (pos < json.size() && json[pos] == '"') ++pos;
        out.push_back(std::move(item));
    }
    return out;
}

int cmd_init(const std::vector<std::string>& args, CliContext& ctx) {
    std::string store_dir = default_store_dir(ctx.env);
    std::string recovery;
    std::string pins_dir;
    for (std::size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "-h" || args[i] == "--help") {
            *ctx.out << usage_text("init");
            return kExitOk;
        } else if (args[i] == "--store" && i + 1 < args.size()) {
            store_dir = args[++i];
        } else if (args[i] == "--recovery" && i + 1 < args.size()) {
            recovery = args[++i];
        } else if (args[i] == "--pins" && i + 1 < args.size()) {
            pins_dir = args[++i];
        } else {
            return refuse(*ctx.err, "INIT", "other", "unknown or incomplete flag: " + args[i]);
        }
    }
    if (store_dir.empty() || has_path_traversal(store_dir)) {
        return refuse(*ctx.err, "INIT", "no-store", "missing or invalid --store path");
    }
    if (!pins_dir.empty() && has_path_traversal(pins_dir)) {
        return refuse(*ctx.err, "INIT", "no-pin", "invalid --pins path");
    }
    std::error_code ec;
    const fs::path sp(store_dir);
    if (fs::exists(sp, ec)) {
        if (!fs::is_directory(sp, ec) || !fs::is_empty(sp, ec)) {
            return refuse(*ctx.err, "INIT", "other", "store directory already exists and is not empty: " + store_dir);
        }
    } else if (!sp.parent_path().empty() && !fs::exists(sp.parent_path(), ec)) {
        return refuse(*ctx.err, "INIT", "no-store", "store parent directory does not exist");
    }

    vault::VaultStore store(store_dir);
    if (const vault::Status st = store.load(); !st.ok()) {
        return refuse(*ctx.err, "INIT", "other", st.format());
    }
    if (!recovery.empty()) {
        if (const vault::Status rst = store.set_recovery_recipient(recovery); !rst.ok()) {
            return refuse(*ctx.err, "INIT", "recovery-key", rst.format());
        }
        if (!pins_dir.empty()) {
            fs::create_directories(pins_dir, ec);
            if (ec) {
                return refuse(*ctx.err, "INIT", "no-pin", "cannot create pins dir: " + ec.message());
            }
            const std::string pin_content = recovery + "\n";
            const vault::Status wst = vault::fs::durable_replace(
                pins_dir + "/recovery.pub", pin_content.data(), pin_content.size());
            if (!wst.ok()) {
                return refuse(*ctx.err, "INIT", "no-pin", wst.format());
            }
        }
    }
    *ctx.out << "SECRETS INIT OK store=" << store_dir << "\n";
    return kExitOk;
}

int cmd_seat(const std::vector<std::string>& args, CliContext& ctx) {
    if (args.size() < 2 || args[1] == "-h" || args[1] == "--help") {
        *ctx.out << usage_text("seat");
        return kExitOk;
    }
    const std::string sub = args[1];
    std::string store_dir = default_store_dir(ctx.env);
    if (sub == "list") {
        for (std::size_t i = 2; i < args.size(); ++i) {
            if (args[i] == "-h" || args[i] == "--help") {
                *ctx.out << usage_text("seat");
                return kExitOk;
            } else if (args[i] == "--store" && i + 1 < args.size()) {
                store_dir = args[++i];
            } else {
                return refuse(*ctx.err, "SEAT", "other", "unknown flag: " + args[i]);
            }
        }
        if (store_dir.empty() || has_path_traversal(store_dir) || !fs::exists(store_dir)) {
            return refuse(*ctx.err, "SEAT", "no-store", "store not found");
        }
        vault::VaultStore store(store_dir);
        if (const vault::Status st = store.load(); !st.ok()) {
            return refuse(*ctx.err, "SEAT", "other", st.format());
        }
        for (const auto& s : store.list_seats()) {
            *ctx.out << s.seat << " ai=" << s.ai_name << " admin=" << (s.is_admin ? "yes" : "no")
                     << " recipient=" << s.pq_recipient << "\n";
        }
        return kExitOk;
    }
    if (sub == "add") {
        std::vector<std::string> pos;
        std::string ai_name;
        vault::Owner owner = vault::Owner::glenn;
        bool is_admin = false;
        bool is_server = false;
        for (std::size_t i = 2; i < args.size(); ++i) {
            if (args[i] == "-h" || args[i] == "--help") {
                *ctx.out << usage_text("seat");
                return kExitOk;
            } else if (args[i] == "--store" && i + 1 < args.size()) {
                store_dir = args[++i];
            } else if (args[i] == "--ai" && i + 1 < args.size()) {
                ai_name = args[++i];
            } else if (args[i] == "--owner" && i + 1 < args.size()) {
                owner = vault::parse_owner(args[++i]);
            } else if (args[i] == "--admin") {
                is_admin = true;
            } else if (args[i] == "--server") {
                is_server = true;
            } else if (!args[i].empty() && args[i][0] == '-') {
                return refuse(*ctx.err, "SEAT", "other", "unknown flag: " + args[i]);
            } else {
                pos.push_back(args[i]);
            }
        }
        if (pos.empty() || pos.size() > 2) {
            return refuse(*ctx.err, "SEAT", "no-seat", "usage: seat add <seat> [<nxpq1...>] --store <dir>");
        }
        const std::string seat = pos[0];
        if (!vault::is_valid_seat_name(seat) || seat == "recovery") {
            return refuse(*ctx.err, "SEAT", "no-seat", "invalid seat name: " + seat);
        }
        if (ai_name.empty()) ai_name = seat;
        if (store_dir.empty() || has_path_traversal(store_dir) || !fs::exists(store_dir)) {
            return refuse(*ctx.err, "SEAT", "no-store", "store not found");
        }
        vault::VaultStore store(store_dir);
        if (const vault::Status st = store.load(); !st.ok()) {
            return refuse(*ctx.err, "SEAT", "other", st.format());
        }
        std::string recipient;
        if (pos.size() == 2) {
            recipient = pos[1];
            const vault::Status rst = store.register_seat(seat, ai_name, owner, recipient, is_admin, is_server);
            if (!rst.ok()) {
                return refuse(*ctx.err, "SEAT", "wrong-recipients", rst.format());
            }
        } else {
            vault::PqIdentity created;
            const vault::Status cst = store.create_seat_identity(seat, ai_name, owner, created, is_admin, is_server);
            if (!cst.ok()) {
                return refuse(*ctx.err, "SEAT", "other", cst.format());
            }
            recipient = created.pub.bech32;
        }
        *ctx.out << "SECRETS SEAT ADD OK seat=" << seat << " recipient=" << recipient << "\n";
        return kExitOk;
    }
    return refuse(*ctx.err, "SEAT", "other", "unknown seat subcommand: " + sub);
}

int cmd_set(const std::vector<std::string>& args, CliContext& ctx) {
    std::string store_dir = default_store_dir(ctx.env);
    std::string seat = default_seat(ctx.env);
    std::string key_file = env_or(ctx.env, "NOVA_SECRETS_KEY");
    std::string name;
    for (std::size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "-h" || args[i] == "--help") {
            *ctx.out << usage_text("set");
            return kExitOk;
        } else if (args[i] == "--store" && i + 1 < args.size()) {
            store_dir = args[++i];
        } else if (args[i] == "--as" && i + 1 < args.size()) {
            seat = args[++i];
        } else if (args[i] == "--key" && i + 1 < args.size()) {
            key_file = args[++i];
        } else if (!args[i].empty() && args[i][0] == '-') {
            return refuse(*ctx.err, "SET", "other", "unknown flag: " + args[i]);
        } else if (name.empty()) {
            name = args[i];
        } else {
            return refuse(*ctx.err, "SET", "other", "unexpected argument: " + args[i]);
        }
    }
    if (!is_valid_env_name(name) || !vault::is_valid_secret_name(name) || is_blocked_identity_env(name)) {
        return refuse(*ctx.err, "SET", "no-name", "invalid or blocked secret name");
    }
    if (store_dir.empty() || has_path_traversal(store_dir) || !fs::exists(store_dir)) {
        return refuse(*ctx.err, "SET", "no-store", "store not found");
    }
    if (!vault::is_valid_seat_name(seat)) {
        return refuse(*ctx.err, "SET", "no-seat", "missing or invalid --as seat");
    }
    if (ctx.in == nullptr) {
        return refuse(*ctx.err, "SET", "other", "no stdin stream available");
    }
    std::string line;
    if (!std::getline(*ctx.in, line)) {
        return refuse(*ctx.err, "SET", "other", "empty secret value on stdin");
    }
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty() || line.size() > kMaxSecretValueBytes) {
        vault::wipe_memory(line.data(), line.size());
        return refuse(*ctx.err, "SET", "other", "secret value must be 1..65536 bytes");
    }
    vault::SecretBytes val(line);
    vault::wipe_memory(line.data(), line.size());

    vault::VaultStore store(store_dir);
    if (const vault::Status st = store.load(); !st.ok()) {
        return refuse(*ctx.err, "SET", "other", st.format());
    }
    vault::PqIdentity id;
    std::string reason, detail;
    if (!load_identity_for_seat(store, seat, key_file, id, reason, detail)) {
        return refuse(*ctx.err, "SET", reason, detail);
    }
    const vault::Status ast = store.accept_secret(seat, name, val, id);
    if (!ast.ok()) {
        return refuse(*ctx.err, "SET", "other", ast.format());
    }
    *ctx.out << "SECRETS SET OK as=" << seat << " name=" << name << "\n";
    return kExitOk;
}

int cmd_names(const std::vector<std::string>& args, CliContext& ctx) {
    std::string store_dir = default_store_dir(ctx.env);
    std::string seat = default_seat(ctx.env);
    std::string key_file = env_or(ctx.env, "NOVA_SECRETS_KEY");
    for (std::size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "-h" || args[i] == "--help") {
            *ctx.out << usage_text("names");
            return kExitOk;
        } else if (args[i] == "--store" && i + 1 < args.size()) {
            store_dir = args[++i];
        } else if (args[i] == "--as" && i + 1 < args.size()) {
            seat = args[++i];
        } else if (args[i] == "--key" && i + 1 < args.size()) {
            key_file = args[++i];
        } else {
            return refuse(*ctx.err, "NAMES", "other", "unknown flag: " + args[i]);
        }
    }
    if (store_dir.empty() || has_path_traversal(store_dir) || !fs::exists(store_dir)) {
        return refuse(*ctx.err, "NAMES", "no-store", "store not found");
    }
    if (!vault::is_valid_seat_name(seat)) {
        return refuse(*ctx.err, "NAMES", "no-seat", "missing or invalid --as seat");
    }
    vault::VaultStore store(store_dir);
    if (const vault::Status st = store.load(); !st.ok()) {
        return refuse(*ctx.err, "NAMES", "other", st.format());
    }
    const vault::SeatRecord* rec = store.find_seat(seat);
    if (rec == nullptr) {
        return refuse(*ctx.err, "NAMES", "no-seat", "unknown seat: " + seat);
    }
    vault::PqIdentity id;
    std::string reason, detail;
    if (!load_identity_for_seat(store, seat, key_file, id, reason, detail)) {
        return refuse(*ctx.err, "NAMES", reason, detail);
    }
    std::vector<std::string> names;
    const vault::Status lst = store.list_secret_names(rec->ai_name, seat, id, names);
    if (!lst.ok()) {
        return refuse(*ctx.err, "NAMES", "not-recipient", lst.format());
    }
    std::size_t refused_count = 0;
    for (const auto& n : names) {
        if (!is_valid_env_name(n) || is_blocked_identity_env(n)) {
            ++refused_count;
            continue;
        }
        *ctx.out << n << "\n";
    }
    if (refused_count > 0) {
        *ctx.err << "refused=" << refused_count << "\n";
    }
    return kExitOk;
}

int cmd_exec(const std::vector<std::string>& args, CliContext& ctx) {
    std::string store_dir = default_store_dir(ctx.env);
    std::string seat = default_seat(ctx.env);
    std::string key_file = env_or(ctx.env, "NOVA_SECRETS_KEY");
    std::string only_csv;
    std::vector<std::string> cmd_argv;
    for (std::size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "--") {
            for (std::size_t j = i + 1; j < args.size(); ++j) cmd_argv.push_back(args[j]);
            break;
        } else if (args[i] == "-h" || args[i] == "--help") {
            *ctx.out << usage_text("exec");
            return kExitOk;
        } else if (args[i] == "--only" && i + 1 < args.size()) {
            only_csv = args[++i];
        } else if (args[i] == "--store" && i + 1 < args.size()) {
            store_dir = args[++i];
        } else if (args[i] == "--as" && i + 1 < args.size()) {
            seat = args[++i];
        } else if (args[i] == "--key" && i + 1 < args.size()) {
            key_file = args[++i];
        } else {
            return refuse(*ctx.err, "EXEC", "other", "unknown flag: " + args[i], kExitExecRefused);
        }
    }
    if (cmd_argv.empty() || cmd_argv[0].empty()) {
        return refuse(*ctx.err, "EXEC", "no-command", "missing command after --", kExitExecRefused);
    }
    std::vector<std::string> only_names;
    std::string reason, detail;
    if (!split_only_list(only_csv, only_names, reason, detail)) {
        return refuse(*ctx.err, "EXEC", reason, detail, kExitExecRefused);
    }
    if (store_dir.empty() || has_path_traversal(store_dir) || !fs::exists(store_dir)) {
        return refuse(*ctx.err, "EXEC", "no-store", "store not found", kExitExecRefused);
    }
    if (!vault::is_valid_seat_name(seat)) {
        return refuse(*ctx.err, "EXEC", "no-seat", "missing or invalid --as seat", kExitExecRefused);
    }
    vault::VaultStore store(store_dir);
    if (const vault::Status st = store.load(); !st.ok()) {
        return refuse(*ctx.err, "EXEC", "other", st.format(), kExitExecRefused);
    }
    const vault::SeatRecord* rec = store.find_seat(seat);
    if (rec == nullptr) {
        return refuse(*ctx.err, "EXEC", "no-seat", "unknown seat: " + seat, kExitExecRefused);
    }
    vault::PqIdentity id;
    if (!load_identity_for_seat(store, seat, key_file, id, reason, detail)) {
        return refuse(*ctx.err, "EXEC", reason, detail, kExitExecRefused);
    }
    std::vector<std::pair<std::string, vault::SecretBytes>> injected;
    injected.reserve(only_names.size());
    for (const auto& name : only_names) {
        vault::SecretBytes val;
        const vault::Status ust = store.unwrap_secret(rec->ai_name, seat, name, id, val);
        if (!ust.ok() || val.empty()) {
            return refuse(*ctx.err, "EXEC", "no-name", "secret unavailable or empty: " + name, kExitExecRefused);
        }
        injected.emplace_back(name, std::move(val));
    }
    if (!ctx.exec_runner) {
        return refuse(*ctx.err, "EXEC", "other", "no exec runner configured", kExitExecRefused);
    }
    ExecInvocation inv;
    inv.argv = std::move(cmd_argv);
    inv.child_env = build_clean_child_env(ctx.env, injected);
    *ctx.err << "SECRETS EXEC STARTING as=" << seat << " keys=" << injected.size()
             << " cmd=" << basename_of(inv.argv[0]) << "\n";
    const ExecOutcome out = ctx.exec_runner(inv);
    for (auto& kv : inv.child_env) {
        vault::wipe_memory(kv.second.data(), kv.second.size());
    }
    return out.exit_code;
}

int cmd_rekey(const std::vector<std::string>& args, CliContext& ctx) {
    std::string store_dir = default_store_dir(ctx.env);
    std::string seat = default_seat(ctx.env);
    std::string key_file = env_or(ctx.env, "NOVA_SECRETS_KEY");
    std::string new_pub;
    for (std::size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "-h" || args[i] == "--help") {
            *ctx.out << usage_text("rekey");
            return kExitOk;
        } else if (args[i] == "--store" && i + 1 < args.size()) {
            store_dir = args[++i];
        } else if (args[i] == "--as" && i + 1 < args.size()) {
            seat = args[++i];
        } else if (args[i] == "--key" && i + 1 < args.size()) {
            key_file = args[++i];
        } else if (args[i] == "--new-pub" && i + 1 < args.size()) {
            new_pub = args[++i];
        } else {
            return refuse(*ctx.err, "REKEY", "other", "unknown flag: " + args[i]);
        }
    }
    if (store_dir.empty() || has_path_traversal(store_dir) || !fs::exists(store_dir)) {
        return refuse(*ctx.err, "REKEY", "no-store", "store not found");
    }
    if (!vault::is_valid_seat_name(seat)) {
        return refuse(*ctx.err, "REKEY", "no-seat", "missing or invalid --as seat");
    }
    if (new_pub.empty()) {
        return refuse(*ctx.err, "REKEY", "wrong-recipients", "missing --new-pub");
    }
    vault::VaultStore store(store_dir);
    if (const vault::Status st = store.load(); !st.ok()) {
        return refuse(*ctx.err, "REKEY", "other", st.format());
    }
    vault::PqIdentity old_id;
    std::string reason, detail;
    if (!load_identity_for_seat(store, seat, key_file, old_id, reason, detail)) {
        return refuse(*ctx.err, "REKEY", reason, detail);
    }
    const vault::Status rst = store.rekey_seat(seat, old_id, new_pub);
    if (!rst.ok()) {
        return refuse(*ctx.err, "REKEY", "wrong-recipients", rst.format());
    }
    *ctx.out << "SECRETS REKEY OK seat=" << seat << "\n";
    return kExitOk;
}

int cmd_mcp_call(const std::vector<std::string>& args, CliContext& ctx) {
    std::string store_dir = default_store_dir(ctx.env);
    std::string seat = default_seat(ctx.env);
    std::string key_file = env_or(ctx.env, "NOVA_SECRETS_KEY");
    for (std::size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "-h" || args[i] == "--help") {
            *ctx.out << usage_text("mcp-call");
            return kExitOk;
        } else if (args[i] == "--store" && i + 1 < args.size()) {
            store_dir = args[++i];
        } else if (args[i] == "--as" && i + 1 < args.size()) {
            seat = args[++i];
        } else if (args[i] == "--key" && i + 1 < args.size()) {
            key_file = args[++i];
        } else {
            return refuse(*ctx.err, "MCP", "other", "unknown flag: " + args[i]);
        }
    }
    if (ctx.in == nullptr) {
        return refuse(*ctx.err, "MCP", "other", "no stdin available");
    }
    std::ostringstream ss;
    ss << ctx.in->rdbuf();
    const std::string req = ss.str();
    const std::string action = extract_json_string(req, "action");
    if (store_dir.empty() || has_path_traversal(store_dir) || !fs::exists(store_dir)) {
        return refuse(*ctx.err, "MCP", "no-store", "store not found");
    }
    vault::VaultStore store(store_dir);
    if (const vault::Status st = store.load(); !st.ok()) {
        return refuse(*ctx.err, "MCP", "other", st.format());
    }
    if (action == "seat_list") {
        *ctx.out << "{\"ok\":true,\"seats\":[";
        const auto seats = store.list_seats();
        for (std::size_t i = 0; i < seats.size(); ++i) {
            if (i > 0) *ctx.out << ",";
            *ctx.out << "\"" << json_escape(seats[i].seat) << "\"";
        }
        *ctx.out << "]}\n";
        return kExitOk;
    }
    if (!vault::is_valid_seat_name(seat)) {
        return refuse(*ctx.err, "MCP", "no-seat", "missing or invalid --as seat");
    }
    const vault::SeatRecord* rec = store.find_seat(seat);
    if (rec == nullptr) {
        return refuse(*ctx.err, "MCP", "no-seat", "unknown seat: " + seat);
    }
    vault::PqIdentity id;
    std::string reason, detail;
    if (!load_identity_for_seat(store, seat, key_file, id, reason, detail)) {
        return refuse(*ctx.err, "MCP", reason, detail);
    }
    if (action == "names") {
        std::vector<std::string> names;
        const vault::Status lst = store.list_secret_names(rec->ai_name, seat, id, names);
        if (!lst.ok()) return refuse(*ctx.err, "MCP", "not-recipient", lst.format());
        *ctx.out << "{\"ok\":true,\"names\":[";
        bool first = true;
        for (const auto& n : names) {
            if (!is_valid_env_name(n) || is_blocked_identity_env(n)) continue;
            if (!first) *ctx.out << ",";
            first = false;
            *ctx.out << "\"" << json_escape(n) << "\"";
        }
        *ctx.out << "]}\n";
        return kExitOk;
    }
    if (action == "exec") {
        const std::vector<std::string> only_names = extract_json_string_array(req, "only");
        const std::vector<std::string> cmd = extract_json_string_array(req, "command");
        const std::string cwd = extract_json_string(req, "cwd");
        if (only_names.empty() || cmd.empty()) {
            return refuse(*ctx.err, "MCP", "no-command", "exec requires non-empty only and command arrays",
                          kExitExecRefused);
        }
        if (!cwd.empty() && has_path_traversal(cwd)) {
            return refuse(*ctx.err, "MCP", "other", "invalid cwd in mcp exec", kExitExecRefused);
        }
        std::set<std::string> seen;
        std::vector<std::pair<std::string, vault::SecretBytes>> injected;
        vault::Redactor redactor;
        for (const auto& n : only_names) {
            if (!is_valid_env_name(n) || is_blocked_identity_env(n) || !seen.insert(n).second) {
                return refuse(*ctx.err, "MCP", "no-name", "invalid or duplicate secret name: " + n, kExitExecRefused);
            }
            vault::SecretBytes val;
            const vault::Status ust = store.unwrap_secret(rec->ai_name, seat, n, id, val);
            if (!ust.ok() || val.empty()) {
                return refuse(*ctx.err, "MCP", "no-name", "secret unavailable: " + n, kExitExecRefused);
            }
            redactor.add_secret(n, val);
            injected.emplace_back(n, std::move(val));
        }
        if (!ctx.exec_runner) {
            return refuse(*ctx.err, "MCP", "other", "no exec runner configured", kExitExecRefused);
        }
        ExecInvocation inv;
        inv.argv = cmd;
        inv.cwd = cwd;
        inv.child_env = build_clean_child_env(ctx.env, injected);
        const ExecOutcome out = ctx.exec_runner(inv);
        for (auto& kv : inv.child_env) {
            vault::wipe_memory(kv.second.data(), kv.second.size());
        }
        const std::string clean_out = redactor.scrub(out.captured_stdout);
        const std::string clean_err = redactor.scrub(out.captured_stderr);
        *ctx.out << "{\"ok\":" << (out.exit_code == 0 ? "true" : "false")
                 << ",\"exit_code\":" << out.exit_code
                 << ",\"stdout\":\"" << json_escape(clean_out)
                 << "\",\"stderr\":\"" << json_escape(clean_err) << "\"}\n";
        return out.exit_code == 0 ? kExitOk : out.exit_code;
    }
    return refuse(*ctx.err, "MCP", "other", "unsupported mcp-call action: " + action);
}

}  // namespace

const std::vector<std::string>& identity_env_blocklist() {
    static const std::vector<std::string> kBlocked = {
        "NOVA_SECRETS_KEY",
        "NOVA_SECRETS_STORE",
        "NOVA_SECRETS_SEAT",
        "NOVA_SECRETS_PINS",
        "SOPS_AGE_KEY",
        "SOPS_AGE_KEY_FILE",
        "SOPS_AGE_KEY_CMD",
        "SOPS_AGE_SSH_PRIVATE_KEY_FILE",
        "SOPS_KEYSERVICE",
    };
    return kBlocked;
}

bool is_blocked_identity_env(std::string_view name) {
    for (const auto& b : identity_env_blocklist()) {
        if (b == name) return true;
    }
    return false;
}

bool is_valid_env_name(std::string_view name) {
    if (name.empty() || name.size() > 128) return false;
    const unsigned char c0 = static_cast<unsigned char>(name[0]);
    if (!std::isalpha(c0) && c0 != '_') return false;
    for (std::size_t i = 1; i < name.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(name[i]);
        if (!std::isalnum(c) && c != '_') return false;
    }
    return true;
}

bool has_path_traversal(std::string_view path) {
    if (path.find('\0') != std::string_view::npos) return true;
    std::size_t i = 0;
    while (i < path.size()) {
        std::size_t j = path.find_first_of("/\\", i);
        if (j == std::string_view::npos) j = path.size();
        if (path.substr(i, j - i) == "..") return true;
        i = j + 1;
    }
    return false;
}

std::map<std::string, std::string> build_clean_child_env(
    const std::map<std::string, std::string>& ambient_env,
    const std::vector<std::pair<std::string, vault::SecretBytes>>& injected) {
    std::map<std::string, std::string> clean;
    for (const auto& kv : ambient_env) {
        if (is_blocked_identity_env(kv.first)) continue;
        clean[kv.first] = kv.second;
    }
    for (const auto& kv : injected) {
        clean[kv.first] = std::string(kv.second.view_utf8());
    }
    return clean;
}

std::string usage_text(std::string_view verb) {
    if (verb.empty()) return kUsageWhole;
    const std::string prefix = "nexus-secrets " + std::string(verb) + " ";
    std::string whole(kUsageWhole);
    std::string out;
    std::size_t pos = 0;
    while (pos < whole.size()) {
        std::size_t next = whole.find("\n\n", pos);
        const std::string para = (next == std::string::npos) ? whole.substr(pos) : whole.substr(pos, next - pos + 2);
        if (para.rfind(prefix, 0) == 0) out += para;
        if (next == std::string::npos) break;
        pos = next + 2;
    }
    return out.empty() ? whole : out;
}

int run_cli(const std::vector<std::string>& args, CliContext& ctx) {
    std::ostringstream sink_out, sink_err;
    if (ctx.out == nullptr) ctx.out = &sink_out;
    if (ctx.err == nullptr) ctx.err = &sink_err;
    if (args.empty() || args[0] == "help" || args[0] == "-h" || args[0] == "--help") {
        *ctx.out << usage_text();
        return kExitOk;
    }
    const std::string& verb = args[0];
    if (verb == "init") return cmd_init(args, ctx);
    if (verb == "seat") return cmd_seat(args, ctx);
    if (verb == "set") return cmd_set(args, ctx);
    if (verb == "names") return cmd_names(args, ctx);
    if (verb == "exec") return cmd_exec(args, ctx);
    if (verb == "rekey") return cmd_rekey(args, ctx);
    if (verb == "mcp-call") return cmd_mcp_call(args, ctx);
    return refuse(*ctx.err, "CLI", "other", "unknown verb: " + verb);
}

}  // namespace nexus::tools::secrets
