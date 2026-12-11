#include "secrets_cli.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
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

#include "nexus/vault/compat.h"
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

nexus-secrets seat remove <seat> --store <dir> [--pins <dir>]
  Remove a seat from the vault store and delete its local vault/grants/key files.

nexus-secrets set <NAME> --store <dir> --as <seat> [--key <file>]
  Read stdin and encrypt the last non-empty line (<= 65536 bytes) into <seat>'s vault; never echoes it.

nexus-secrets grant NAME[,NAME] --to <seat> --store <dir> --as <seat> [--key <file>] [--pins <dir>] [--pub <nxpq1...>]
  Grant named secrets from --as seat to --to seat, sealed exclusively to --to (and recovery) PQ recipients.

nexus-secrets names --store <dir> --as <seat> [--key <file>]
  List secret names in <seat>'s vault and grants, one per line. Never prints secret values.

nexus-secrets exec --only NAME[,NAME] --store <dir> --as <seat> [--key <file>] -- <cmd> [args...]
  Unwrap only the named secrets, strip identity and unselected seat env vars, and execute <cmd>.
  Exit: command's status; 125 when refused before the command ran.

nexus-secrets rekey --store <dir> --as <seat> --key <file> --new-pub <nxpq1...>
  Re-seal <seat>'s vault to a new post-quantum recipient (refuses classical/invalid recipients).

nexus-secrets registry --store <dir> --as <seat> [--key <file>] [--pg <dsn>] [--actor <ai>] [--password-secret <NAME>] [--timeout <sec>] -- <nova-config args...>
  Run nova-config with the seat's registry password, enforcing read/write permissions and redacting output.

nexus-secrets import --from <file> [--age-key <file>] [--format auto|sops|age|kv] --store <dir> --as <seat> [--key <file>]
  Import secrets from a SOPS/age (classic or age1pq1) or legacy key-value file into <seat>'s PQ vault.

nexus-secrets mcp-call --store <dir> --as <seat> [--key <file>]
  Read one JSON vault request (action: names|seat_list|exec|registry) from stdin and print redacted JSON result.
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

std::string to_lower_ascii(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

std::string trim_copy(std::string_view sv) {
    std::size_t b = 0;
    while (b < sv.size() && std::isspace(static_cast<unsigned char>(sv[b]))) ++b;
    std::size_t e = sv.size();
    while (e > b && std::isspace(static_cast<unsigned char>(sv[e - 1]))) --e;
    return std::string(sv.substr(b, e - b));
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

// Strict RFC 8259 recursive-descent JSON parser (zero third-party dependencies, depth-bounded).
struct JsonValue {
    enum class Kind { Null, Bool, Int, Double, String, Array, Object };
    Kind kind = Kind::Null;
    bool bool_val = false;
    std::int64_t int_val = 0;
    double double_val = 0.0;
    std::string str_val;
    std::vector<JsonValue> arr_val;
    std::map<std::string, JsonValue> obj_val;

    const JsonValue* get(std::string_view key) const {
        if (kind != Kind::Object) return nullptr;
        const auto it = obj_val.find(std::string(key));
        return it == obj_val.end() ? nullptr : &it->second;
    }
};

class JsonParser {
public:
    explicit JsonParser(std::string_view input) : s_(input) {}

    bool parse(JsonValue& out) {
        skip_ws();
        if (!parse_value(out, 0)) return false;
        skip_ws();
        return pos_ == s_.size();
    }

private:
    static constexpr int kMaxDepth = 32;

    void skip_ws() {
        while (pos_ < s_.size()) {
            const char c = s_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    bool parse_value(JsonValue& out, int depth) {
        if (depth > kMaxDepth || pos_ >= s_.size()) return false;
        const char c = s_[pos_];
        if (c == '{') return parse_object(out, depth + 1);
        if (c == '[') return parse_array(out, depth + 1);
        if (c == '"') {
            out = JsonValue{};
            out.kind = JsonValue::Kind::String;
            return parse_string(out.str_val);
        }
        if (c == 't') return parse_literal("true", JsonValue::Kind::Bool, true, out);
        if (c == 'f') return parse_literal("false", JsonValue::Kind::Bool, false, out);
        if (c == 'n') return parse_literal("null", JsonValue::Kind::Null, false, out);
        if (c == '-' || (c >= '0' && c <= '9')) return parse_number(out);
        return false;
    }

    bool parse_literal(std::string_view lit, JsonValue::Kind k, bool bv, JsonValue& out) {
        if (s_.substr(pos_, lit.size()) != lit) return false;
        pos_ += lit.size();
        out = JsonValue{};
        out.kind = k;
        out.bool_val = bv;
        return true;
    }

    static bool hex_val(char c, unsigned& out) {
        if (c >= '0' && c <= '9') { out = static_cast<unsigned>(c - '0'); return true; }
        if (c >= 'a' && c <= 'f') { out = static_cast<unsigned>(10 + (c - 'a')); return true; }
        if (c >= 'A' && c <= 'F') { out = static_cast<unsigned>(10 + (c - 'A')); return true; }
        return false;
    }

    static void append_utf8(std::string& dst, std::uint32_t cp) {
        if (cp <= 0x7Fu) {
            dst.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FFu) {
            dst.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            dst.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0xFFFFu) {
            dst.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            dst.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            dst.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0x10FFFFu) {
            dst.push_back(static_cast<char>(0xF0u | (cp >> 18)));
            dst.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
            dst.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            dst.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }

    bool parse_hex4(std::uint32_t& out) {
        if (pos_ + 4 > s_.size()) return false;
        std::uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            unsigned d = 0;
            if (!hex_val(s_[pos_++], d)) return false;
            v = (v << 4) | d;
        }
        out = v;
        return true;
    }

    bool parse_string(std::string& out) {
        out.clear();
        if (pos_ >= s_.size() || s_[pos_] != '"') return false;
        ++pos_;
        while (pos_ < s_.size()) {
            const unsigned char c = static_cast<unsigned char>(s_[pos_++]);
            if (c == '"') return true;
            if (c < 0x20u) return false;  // unescaped control char invalid in RFC 8259
            if (c == '\\') {
                if (pos_ >= s_.size()) return false;
                const char esc = s_[pos_++];
                switch (esc) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        std::uint32_t cp = 0;
                        if (!parse_hex4(cp)) return false;
                        if (cp >= 0xD800u && cp <= 0xDBFFu) {
                            if (pos_ + 2 > s_.size() || s_[pos_] != '\\' || s_[pos_ + 1] != 'u') return false;
                            pos_ += 2;
                            std::uint32_t lo = 0;
                            if (!parse_hex4(lo) || lo < 0xDC00u || lo > 0xDFFFu) return false;
                            cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
                        } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                            return false;
                        }
                        append_utf8(out, cp);
                        break;
                    }
                    default:
                        return false;
                }
            } else {
                out.push_back(static_cast<char>(c));
            }
        }
        return false;
    }

    bool parse_number(JsonValue& out) {
        const std::size_t start = pos_;
        if (pos_ < s_.size() && s_[pos_] == '-') ++pos_;
        if (pos_ >= s_.size()) return false;
        if (s_[pos_] == '0') {
            ++pos_;
        } else if (s_[pos_] >= '1' && s_[pos_] <= '9') {
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        } else {
            return false;
        }
        bool is_float = false;
        if (pos_ < s_.size() && s_[pos_] == '.') {
            is_float = true;
            ++pos_;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') return false;
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            is_float = true;
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') return false;
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        const std::string tok(s_.substr(start, pos_ - start));
        out = JsonValue{};
        if (!is_float) {
            try {
                std::size_t idx = 0;
                out.int_val = std::stoll(tok, &idx);
                if (idx == tok.size()) {
                    out.kind = JsonValue::Kind::Int;
                    return true;
                }
            } catch (...) {
                // Fall through to double
            }
        }
        try {
            std::size_t idx = 0;
            out.double_val = std::stod(tok, &idx);
            if (idx != tok.size() || !std::isfinite(out.double_val)) return false;
            out.kind = JsonValue::Kind::Double;
            return true;
        } catch (...) {
            return false;
        }
    }

    bool parse_array(JsonValue& out, int depth) {
        if (pos_ >= s_.size() || s_[pos_] != '[') return false;
        ++pos_;
        out = JsonValue{};
        out.kind = JsonValue::Kind::Array;
        skip_ws();
        if (pos_ < s_.size() && s_[pos_] == ']') {
            ++pos_;
            return true;
        }
        for (;;) {
            skip_ws();
            JsonValue elem;
            if (!parse_value(elem, depth)) return false;
            out.arr_val.push_back(std::move(elem));
            skip_ws();
            if (pos_ >= s_.size()) return false;
            if (s_[pos_] == ']') {
                ++pos_;
                return true;
            }
            if (s_[pos_] != ',') return false;
            ++pos_;
        }
    }

    bool parse_object(JsonValue& out, int depth) {
        if (pos_ >= s_.size() || s_[pos_] != '{') return false;
        ++pos_;
        out = JsonValue{};
        out.kind = JsonValue::Kind::Object;
        skip_ws();
        if (pos_ < s_.size() && s_[pos_] == '}') {
            ++pos_;
            return true;
        }
        for (;;) {
            skip_ws();
            std::string key;
            if (!parse_string(key)) return false;
            skip_ws();
            if (pos_ >= s_.size() || s_[pos_] != ':') return false;
            ++pos_;
            skip_ws();
            JsonValue val;
            if (!parse_value(val, depth)) return false;
            if (out.obj_val.find(key) != out.obj_val.end()) {
                return false;  // reject duplicate keys to prevent request smuggling
            }
            out.obj_val.emplace(std::move(key), std::move(val));
            skip_ws();
            if (pos_ >= s_.size()) return false;
            if (s_[pos_] == '}') {
                ++pos_;
                return true;
            }
            if (s_[pos_] != ',') return false;
            ++pos_;
        }
    }

    std::string_view s_;
    std::size_t pos_ = 0;
};

bool json_get_string(const JsonValue& obj, std::string_view key, std::string& out, bool required) {
    const JsonValue* v = obj.get(key);
    if (v == nullptr || v->kind == JsonValue::Kind::Null) return !required;
    if (v->kind != JsonValue::Kind::String) return false;
    out = v->str_val;
    return true;
}

bool json_get_string_array(const JsonValue& obj, std::string_view key, std::vector<std::string>& out, bool required) {
    out.clear();
    const JsonValue* v = obj.get(key);
    if (v == nullptr || v->kind == JsonValue::Kind::Null) return !required;
    if (v->kind != JsonValue::Kind::Array) return false;
    out.reserve(v->arr_val.size());
    for (const auto& elem : v->arr_val) {
        if (elem.kind != JsonValue::Kind::String) return false;
        out.push_back(elem.str_val);
    }
    return true;
}

bool json_get_int(const JsonValue& obj, std::string_view key, int& out) {
    const JsonValue* v = obj.get(key);
    if (v == nullptr || v->kind == JsonValue::Kind::Null) return true;
    if (v->kind != JsonValue::Kind::Int) return false;
    if (v->int_val < -1000000 || v->int_val > 1000000) return false;
    out = static_cast<int>(v->int_val);
    return true;
}

// Read a regular, non-symlink, single-link, owner-only 0600 key file from a non-symlink parent dir
// into a wiped SecretBytes buffer (TOCTOU-safe via open(parent, O_DIRECTORY|O_NOFOLLOW) + openat).
bool read_key_file_secure(const std::string& path, vault::SecretBytes& out, std::string& err_out) {
    out.clear();
    if (path.empty() || has_path_traversal(path)) {
        err_out = "invalid key file path";
        return false;
    }
#if !defined(_WIN32)
    const fs::path p(path);
    const std::string base = p.filename().string();
    if (base.empty() || base == "." || base == "..") {
        err_out = "invalid key file basename";
        return false;
    }
    const fs::path parent = p.has_parent_path() ? p.parent_path() : fs::path(".");
    const std::string parent_str = parent.empty() ? std::string(".") : parent.string();

    int dir_flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC;
#ifdef O_NOFOLLOW
    dir_flags |= O_NOFOLLOW;
#endif
    const int dfd = ::open(parent_str.c_str(), dir_flags);
    if (dfd < 0) {
        if (errno == ELOOP || errno == ENOTDIR) {
            err_out = "refusing key file in symlinked or non-directory parent";
        } else {
            err_out = std::string("cannot open key parent directory: ") + std::strerror(errno);
        }
        return false;
    }

    int flags = O_RDONLY | O_CLOEXEC;
#ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
#endif
    const int fd = ::openat(dfd, base.c_str(), flags);
    ::close(dfd);
    if (fd < 0) {
        if (errno == ELOOP) {
            err_out = "refusing symlinked key file";
        } else {
            err_out = std::string("cannot open key file: ") + std::strerror(errno);
        }
        return false;
    }
    struct stat st{};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        ::close(fd);
        err_out = "key file is not a regular file";
        return false;
    }
    if (st.st_nlink != 1) {
        ::close(fd);
        err_out = "refusing hardlinked key file";
        return false;
    }
    if (st.st_uid != ::geteuid()) {
        ::close(fd);
        err_out = "key file owned by another user";
        return false;
    }
    if ((st.st_mode & 0077) != 0) {
        ::close(fd);
        err_out = "key file permissions too open (require 0600)";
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
    vault::Status rs = vault::fs::secure_read_file(path, kMaxSecretValueBytes, out, true);
    if (!rs.ok()) {
        err_out = rs.format();
        return false;
    }
    return !out.empty();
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

std::string grants_file_path(const std::string& store_dir, const std::string& seat) {
    return store_dir + "/seats/" + seat + ".grants.nv2";
}

// Loads all secrets for `seat` from both `<seat>.nv2` and `<seat>.grants.nv2` (if present),
// refusing any name that appears in both files (matching Go's `inBoth` rule).
bool load_seat_all_secrets(vault::VaultStore& store, const std::string& store_dir,
                           const std::string& seat, const vault::SeatRecord& rec,
                           const vault::PqIdentity& id,
                           std::map<std::string, vault::SecretBytes>& secrets_out,
                           std::string& reason_out, std::string& err_out) {
    secrets_out.clear();
    vault::VaultPayload own_payload;
    const vault::Status ost = store.load_seat_payload(rec.ai_name, seat, id, own_payload, true);
    if (!ost.ok()) {
        reason_out = "not-recipient";
        err_out = ost.format();
        return false;
    }
    for (auto& kv : own_payload.secrets) {
        secrets_out.emplace(kv.first, std::move(kv.second));
    }

    const std::string gpath = grants_file_path(store_dir, seat);
    std::error_code ec;
    if (fs::exists(gpath, ec)) {
        vault::SecretBytes raw_grants;
        const vault::Status rs = vault::fs::secure_read_file(gpath, 16u * 1024u * 1024u, raw_grants, true);
        if (!rs.ok()) {
            secrets_out.clear();
            reason_out = "not-regular";
            err_out = rs.format();
            return false;
        }
        std::vector<std::uint8_t> blob(raw_grants.data(), raw_grants.data() + raw_grants.size());
        vault::VaultPayload grants_payload;
        const vault::Status gst = vault::open_vault_v2(blob, seat, id, grants_payload);
        vault::wipe_memory(blob.data(), blob.size());
        if (!gst.ok()) {
            secrets_out.clear();
            reason_out = "not-recipient";
            err_out = gst.format();
            return false;
        }
        for (auto& kv : grants_payload.secrets) {
            if (secrets_out.find(kv.first) != secrets_out.end()) {
                secrets_out.clear();
                reason_out = "duplicate-name";
                err_out = "secret exists in both seat vault and grants file: " + kv.first;
                return false;
            }
            secrets_out.emplace(kv.first, std::move(kv.second));
        }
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
            err_out = "invalid secret name";
            return false;
        }
        if (is_blocked_identity_env(tok)) {
            reason_out = "no-name";
            err_out = "refusing identity environment variable name";
            return false;
        }
        if (!seen.insert(tok).second) {
            reason_out = "duplicate-name";
            err_out = "duplicate secret name";
            return false;
        }
        out.push_back(tok);
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
    return !out.empty();
}

std::size_t partial_secret_suffix_len(
    std::string_view text,
    const std::vector<std::pair<std::string, vault::SecretBytes>>& secrets) {
    std::size_t cut = 0;
    for (const auto& kv : secrets) {
        const std::string_view v = kv.second.view_utf8();
        if (v.size() <= 1) continue;
        const std::size_t max_n = std::min(v.size() - 1, text.size());
        for (std::size_t n = max_n; n > cut; --n) {
            if (text.substr(text.size() - n) == v.substr(0, n)) {
                cut = n;
                break;
            }
        }
    }
    return cut;
}

std::string redact_captured_stream(
    std::string& raw,
    std::size_t dropped,
    const vault::Redactor& redactor,
    const std::vector<std::pair<std::string, vault::SecretBytes>>& injected) {
    std::size_t total_dropped = dropped;
    if (total_dropped > 0 && !raw.empty()) {
        const std::size_t cut = partial_secret_suffix_len(raw, injected);
        if (cut > 0) {
            raw.resize(raw.size() - cut);
            total_dropped += cut;
        }
    }
    std::string clean = redactor.scrub(raw);
    vault::wipe_memory(raw.data(), raw.size());
    raw.clear();
    if (total_dropped > 0) {
        clean += "\n[" + std::to_string(total_dropped) + " bytes of output not shown]\n";
    }
    return clean;
}

bool is_server_registry_flag(std::string_view a) {
    if (a.size() < 3 || a[0] != '-') return false;
    std::string_view rest = a.substr(1);
    if (!rest.empty() && rest[0] == '-') rest = rest.substr(1);
    for (std::string_view name : {"pg", "actor", "output"}) {
        if (rest == name) return true;
        if (rest.size() > name.size() && rest.substr(0, name.size()) == name && rest[name.size()] == '=') {
            return true;
        }
    }
    return false;
}

bool is_plain_word(std::string_view s) {
    return !s.empty() && s[0] != '-';
}

// Mirrors Go's registryGrant/allows: returns true if allowed for caller (is_admin or read-only).
bool check_registry_args(const std::vector<std::string>& rargs, bool is_admin, std::string& err_out) {
    if (rargs.empty()) {
        err_out = "nova-config: give its arguments after --";
        return false;
    }
    if (rargs.size() >= 2 && rargs[0] == "friend" && rargs[1] == "watch") {
        err_out = "nova-config: friend watch streams indefinitely and is refused";
        return false;
    }
    for (const auto& a : rargs) {
        if (is_server_registry_flag(a)) {
            err_out = "nova-config: --pg, --actor and --output are set by nexus, never by a caller";
            return false;
        }
    }
    if (is_admin) return true;

    const std::string& verb = rargs[0];
    const std::size_t nrest = rargs.size() - 1;
    if (verb == "help") {
        if (nrest <= 2) {
            bool ok = true;
            for (std::size_t i = 1; i < rargs.size(); ++i) {
                if (!is_plain_word(rargs[i])) ok = false;
            }
            if (ok) return true;
        }
        err_out = "nova-config: non-admin caller only permitted read-only registry verbs";
        return false;
    }
    if (verb == "schema") {
        if (nrest == 0) return true;
        err_out = "nova-config: non-admin caller only permitted read-only registry verbs";
        return false;
    }
    if (verb == "inventory") {
        if (nrest == 0 || (nrest == 1 && rargs[1] == "--list") ||
            (nrest == 2 && (rargs[1] == "--host" || rargs[1] == "--group" || rargs[1] == "--hosts") &&
             is_plain_word(rargs[2]))) {
            return true;
        }
        err_out = "nova-config: non-admin caller only permitted read-only registry verbs";
        return false;
    }
    if (verb == "history") {
        int words = 0;
        for (std::size_t i = 1; i < rargs.size(); ++i) {
            const std::string& a = rargs[i];
            if (a == "--json") continue;
            if ((a == "--since" || a == "--max") && i + 1 < rargs.size() && is_plain_word(rargs[i + 1])) {
                ++i;
                continue;
            }
            if (a.rfind("--since=", 0) == 0 || a.rfind("--max=", 0) == 0) continue;
            if (is_plain_word(a) && words < 2) {
                ++words;
                continue;
            }
            err_out = "nova-config: non-admin caller only permitted read-only registry verbs";
            return false;
        }
        return true;
    }
    static const std::set<std::string> kKinds = {
        "machine", "service", "friend", "harness", "provider", "model", "rented"
    };
    if (kKinds.count(verb) == 0 || nrest == 0) {
        err_out = "nova-config: non-admin caller only permitted read-only registry verbs";
        return false;
    }
    const std::string& op = rargs[1];
    if (op == "list" && (nrest == 1 || (nrest == 2 && rargs[2] == "--json"))) {
        return true;
    }
    if (op == "show" && ((nrest == 2 && is_plain_word(rargs[2])) ||
                         (nrest == 3 && is_plain_word(rargs[2]) && rargs[3] == "--json"))) {
        return true;
    }
    err_out = "nova-config: write operation requires admin seat";
    return false;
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
            return refuse(*ctx.err, "INIT", "other",
                          "unknown or incomplete flag (argc=" + std::to_string(args.size()) + ")");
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
            return refuse(*ctx.err, "INIT", "other", "store directory already exists and is not empty");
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
                return refuse(*ctx.err, "INIT", "no-pin", "cannot create pins dir");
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
    if (args.size() < 2) {
        return refuse(*ctx.err, "SEAT", "other", "seat requires subcommand: add, list, or remove");
    }
    if (args[1] == "-h" || args[1] == "--help") {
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
                return refuse(*ctx.err, "SEAT", "other",
                              "unknown flag (argc=" + std::to_string(args.size()) + ")");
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
                return refuse(*ctx.err, "SEAT", "other",
                              "unknown flag (argc=" + std::to_string(args.size()) + ")");
            } else {
                pos.push_back(args[i]);
            }
        }
        if (pos.empty() || pos.size() > 2) {
            return refuse(*ctx.err, "SEAT", "no-seat", "usage: seat add <seat> [<nxpq1...>] --store <dir>");
        }
        const std::string seat = pos[0];
        if (!vault::is_valid_seat_name(seat) || to_lower_ascii(seat) == "recovery") {
            return refuse(*ctx.err, "SEAT", "no-seat", "invalid seat name");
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
    if (sub == "remove") {
        std::string pins_dir = env_or(ctx.env, "NOVA_SECRETS_PINS");
        std::vector<std::string> pos;
        for (std::size_t i = 2; i < args.size(); ++i) {
            if (args[i] == "-h" || args[i] == "--help") {
                *ctx.out << usage_text("seat");
                return kExitOk;
            } else if (args[i] == "--store" && i + 1 < args.size()) {
                store_dir = args[++i];
            } else if (args[i] == "--pins" && i + 1 < args.size()) {
                pins_dir = args[++i];
            } else if (!args[i].empty() && args[i][0] == '-') {
                return refuse(*ctx.err, "SEAT", "other",
                              "unknown flag (argc=" + std::to_string(args.size()) + ")");
            } else {
                pos.push_back(args[i]);
            }
        }
        if (pos.size() != 1) {
            return refuse(*ctx.err, "SEAT", "no-seat",
                          "usage: seat remove <seat> --store <dir> (argc=" + std::to_string(args.size()) + ")");
        }
        const std::string seat = pos[0];
        if (!vault::is_valid_seat_name(seat) || to_lower_ascii(seat) == "recovery") {
            return refuse(*ctx.err, "SEAT", "no-seat", "invalid seat name");
        }
        if (store_dir.empty() || has_path_traversal(store_dir) || !fs::exists(store_dir)) {
            return refuse(*ctx.err, "SEAT", "no-store", "store not found");
        }
        if (!pins_dir.empty()) {
            if (has_path_traversal(pins_dir)) {
                return refuse(*ctx.err, "SEAT", "no-pin", "invalid --pins path");
            }
            std::error_code ec;
            if (fs::exists(fs::path(pins_dir) / (seat + ".ledger"), ec)) {
                return refuse(*ctx.err, "SEAT", "other",
                              "grant ledger exists for seat; delete ledger and pin first");
            }
        }
        vault::VaultStore store(store_dir);
        if (const vault::Status st = store.load(); !st.ok()) {
            return refuse(*ctx.err, "SEAT", "other", st.format());
        }
        const vault::Status rmst = store.remove_seat(seat);
        if (!rmst.ok()) {
            return refuse(*ctx.err, "SEAT", "no-seat", rmst.format());
        }
        *ctx.out << "SECRETS SEAT REMOVE OK seat=" << seat << "\n";
        return kExitOk;
    }
    return refuse(*ctx.err, "SEAT", "other",
                  "unknown seat subcommand (argc=" + std::to_string(args.size()) + ")");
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
            return refuse(*ctx.err, "SET", "other",
                          "unknown flag (argc=" + std::to_string(args.size()) + ")");
        } else if (name.empty()) {
            name = args[i];
        } else {
            return refuse(*ctx.err, "SET", "other",
                          "unexpected argument count (argc=" + std::to_string(args.size()) + ")");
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

    // Validate store, seat, and key BEFORE reading stdin (so a doomed set never consumes the value).
    vault::VaultStore store(store_dir);
    if (const vault::Status st = store.load(); !st.ok()) {
        return refuse(*ctx.err, "SET", "other", st.format());
    }
    if (store.find_seat(seat) == nullptr) {
        return refuse(*ctx.err, "SET", "no-seat", "unknown seat");
    }
    vault::PqIdentity id;
    std::string reason, detail;
    if (!load_identity_for_seat(store, seat, key_file, id, reason, detail)) {
        return refuse(*ctx.err, "SET", reason, detail);
    }

    // Read stdin and keep the LAST non-empty line (matching Go parity).
    std::string last_non_empty;
    std::string line;
    while (std::getline(*ctx.in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.find('\0') != std::string::npos || line.size() > kMaxSecretValueBytes) {
            vault::wipe_memory(line.data(), line.size());
            vault::wipe_memory(last_non_empty.data(), last_non_empty.size());
            return refuse(*ctx.err, "SET", "other", "secret value must be 1..65536 bytes without NUL");
        }
        if (!line.empty()) {
            vault::wipe_memory(last_non_empty.data(), last_non_empty.size());
            last_non_empty = line;
        }
        vault::wipe_memory(line.data(), line.size());
    }
    if (last_non_empty.empty()) {
        return refuse(*ctx.err, "SET", "other", "empty secret value on stdin");
    }
    vault::SecretBytes val(last_non_empty);
    vault::wipe_memory(last_non_empty.data(), last_non_empty.size());

    const vault::Status ast = store.accept_secret(seat, name, val, id);
    if (!ast.ok()) {
        return refuse(*ctx.err, "SET", "other", ast.format());
    }
    *ctx.out << "SECRETS SET OK as=" << seat << " name=" << name << "\n";
    return kExitOk;
}

int cmd_grant(const std::vector<std::string>& args, CliContext& ctx) {
    std::string store_dir = default_store_dir(ctx.env);
    std::string seat = default_seat(ctx.env);
    std::string key_file = env_or(ctx.env, "NOVA_SECRETS_KEY");
    std::string pins_dir = env_or(ctx.env, "NOVA_SECRETS_PINS");
    std::string to_seat;
    std::string pub_override;
    std::string names_csv;

    for (std::size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "-h" || args[i] == "--help") {
            *ctx.out << usage_text("grant");
            return kExitOk;
        } else if (args[i] == "--store" && i + 1 < args.size()) {
            store_dir = args[++i];
        } else if (args[i] == "--as" && i + 1 < args.size()) {
            seat = args[++i];
        } else if (args[i] == "--key" && i + 1 < args.size()) {
            key_file = args[++i];
        } else if (args[i] == "--pins" && i + 1 < args.size()) {
            pins_dir = args[++i];
        } else if (args[i] == "--to" && i + 1 < args.size()) {
            to_seat = args[++i];
        } else if (args[i] == "--pub" && i + 1 < args.size()) {
            pub_override = args[++i];
        } else if (!args[i].empty() && args[i][0] == '-') {
            return refuse(*ctx.err, "GRANT", "other",
                          "unknown flag (argc=" + std::to_string(args.size()) + ")");
        } else if (names_csv.empty()) {
            names_csv = args[i];
        } else {
            return refuse(*ctx.err, "GRANT", "other",
                          "unexpected argument count (argc=" + std::to_string(args.size()) + ")");
        }
    }

    std::vector<std::string> grant_names;
    std::string reason, detail;
    if (!split_only_list(names_csv, grant_names, reason, detail)) {
        return refuse(*ctx.err, "GRANT", reason, detail);
    }
    if (store_dir.empty() || has_path_traversal(store_dir) || !fs::exists(store_dir)) {
        return refuse(*ctx.err, "GRANT", "no-store", "store not found");
    }
    if (!vault::is_valid_seat_name(seat)) {
        return refuse(*ctx.err, "GRANT", "no-seat", "missing or invalid --as seat");
    }
    if (!vault::is_valid_seat_name(to_seat) || to_lower_ascii(to_seat) == "recovery" ||
        to_lower_ascii(to_seat) == to_lower_ascii(seat)) {
        return refuse(*ctx.err, "GRANT", "no-seat", "invalid --to seat (cannot be self or recovery)");
    }
    if (!pins_dir.empty() && has_path_traversal(pins_dir)) {
        return refuse(*ctx.err, "GRANT", "no-pin", "invalid --pins path");
    }

    vault::VaultStore store(store_dir);
    if (const vault::Status st = store.load(); !st.ok()) {
        return refuse(*ctx.err, "GRANT", "other", st.format());
    }
    const vault::SeatRecord* from_rec = store.find_seat(seat);
    if (from_rec == nullptr) {
        return refuse(*ctx.err, "GRANT", "no-seat", "unknown --as seat");
    }
    const vault::SeatRecord* to_rec = store.find_seat(to_seat);
    if (to_rec == nullptr) {
        return refuse(*ctx.err, "GRANT", "no-seat", "unknown --to seat");
    }

    vault::PqIdentity granter_id;
    if (!load_identity_for_seat(store, seat, key_file, granter_id, reason, detail)) {
        return refuse(*ctx.err, "GRANT", reason, detail);
    }

    // Target PQ recipient must be valid PQ and never equal to the granter's own key.
    std::string target_pub = pub_override.empty() ? to_rec->pq_recipient : pub_override;
    vault::PqPublicKey target_pk;
    if (const vault::Status vs = vault::validate_pq_recipient(target_pub, &target_pk, to_seat); !vs.ok()) {
        return refuse(*ctx.err, "GRANT", "wrong-recipients", vs.format());
    }
    if (target_pk.bech32 == granter_id.pub.bech32) {
        return refuse(*ctx.err, "GRANT", "no-pin", "grant recipient cannot be granter's own key");
    }
    if (target_pk.bech32 != to_rec->pq_recipient) {
        return refuse(*ctx.err, "GRANT", "key-changed", "target seat recipient does not match store registry");
    }

    // Optional pin verification / creation under --pins.
    if (!pins_dir.empty()) {
        std::error_code ec;
        fs::create_directories(pins_dir, ec);
        if (ec) {
            return refuse(*ctx.err, "GRANT", "no-pin", "cannot create pins directory");
        }
        const std::string pin_file = pins_dir + "/" + to_seat + ".pub";
        if (fs::exists(pin_file, ec)) {
            std::string pinned_pub;
            if (const vault::Status prs = vault::fs::secure_read_public_file(pin_file, 4096, pinned_pub); !prs.ok()) {
                return refuse(*ctx.err, "GRANT", "no-pin", prs.format());
            }
            if (trim_copy(pinned_pub) != target_pk.bech32) {
                return refuse(*ctx.err, "GRANT", "key-changed", "target seat pin does not match key");
            }
        } else {
            const std::string content = target_pk.bech32 + "\n";
            if (const vault::Status pws = vault::fs::durable_replace(pin_file, content.data(), content.size()); !pws.ok()) {
                return refuse(*ctx.err, "GRANT", "no-pin", pws.format());
            }
        }
    }

    // Unwrap named secrets from granter's vault.
    std::map<std::string, vault::SecretBytes> all_from;
    if (!load_seat_all_secrets(store, store_dir, seat, *from_rec, granter_id, all_from, reason, detail)) {
        return refuse(*ctx.err, "GRANT", reason, detail);
    }

    vault::VaultPayload grant_payload;
    grant_payload.generation = 1;
    for (const auto& n : grant_names) {
        const auto it = all_from.find(n);
        if (it == all_from.end() || it->second.empty()) {
            return refuse(*ctx.err, "GRANT", "no-name", "granter does not hold secret: " + n);
        }
        grant_payload.secrets.emplace(n, it->second);
    }

    // Seal exclusively to target seat (+ recovery PQ key if configured); granter key is NEVER a recipient.
    std::vector<vault::PqPublicKey> recipients;
    recipients.push_back(target_pk);
    if (!store.recovery_recipient().empty()) {
        vault::PqPublicKey rec_pk;
        if (const vault::Status rvs = vault::validate_pq_recipient(store.recovery_recipient(), &rec_pk, "recovery");
            !rvs.ok()) {
            return refuse(*ctx.err, "GRANT", "recovery-key", rvs.format());
        }
        if (rec_pk.bech32 == granter_id.pub.bech32) {
            return refuse(*ctx.err, "GRANT", "no-pin", "recovery recipient cannot be granter's own key");
        }
        if (rec_pk.bech32 != target_pk.bech32) {
            recipients.push_back(rec_pk);
        }
    }

    std::vector<std::uint8_t> sealed_blob;
    if (const vault::Status sst = vault::seal_vault_v2(to_seat, recipients, grant_payload, sealed_blob, 256);
        !sst.ok()) {
        return refuse(*ctx.err, "GRANT", "wrong-recipients", sst.format());
    }
    if (const vault::Status dst = vault::fs::ensure_private_dir(store_dir + "/seats"); !dst.ok()) {
        return refuse(*ctx.err, "GRANT", "other", dst.format());
    }
    const std::string gpath = grants_file_path(store_dir, to_seat);
    if (const vault::Status wst = vault::fs::durable_replace(gpath, sealed_blob.data(), sealed_blob.size());
        !wst.ok()) {
        return refuse(*ctx.err, "GRANT", "other", wst.format());
    }

    if (!pins_dir.empty()) {
        std::string ledger;
        for (const auto& n : grant_names) {
            ledger += n + "\n";
        }
        const std::string lpath = pins_dir + "/" + to_seat + ".ledger";
        if (const vault::Status lws = vault::fs::durable_replace(lpath, ledger.data(), ledger.size()); !lws.ok()) {
            return refuse(*ctx.err, "GRANT", "other", lws.format());
        }
    }

    *ctx.out << "SECRETS GRANT OK from=" << seat << " to=" << to_seat << " count=" << grant_names.size() << "\n";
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
            return refuse(*ctx.err, "NAMES", "other",
                          "unknown flag (argc=" + std::to_string(args.size()) + ")");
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
        return refuse(*ctx.err, "NAMES", "no-seat", "unknown seat");
    }
    vault::PqIdentity id;
    std::string reason, detail;
    if (!load_identity_for_seat(store, seat, key_file, id, reason, detail)) {
        return refuse(*ctx.err, "NAMES", reason, detail);
    }
    std::map<std::string, vault::SecretBytes> all_secrets;
    if (!load_seat_all_secrets(store, store_dir, seat, *rec, id, all_secrets, reason, detail)) {
        return refuse(*ctx.err, "NAMES", reason, detail);
    }
    std::size_t refused_count = 0;
    for (const auto& kv : all_secrets) {
        if (!is_valid_env_name(kv.first) || is_blocked_identity_env(kv.first)) {
            ++refused_count;
            continue;
        }
        *ctx.out << kv.first << "\n";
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
            return refuse(*ctx.err, "EXEC", "other",
                          "unknown flag (argc=" + std::to_string(args.size()) + ")", kExitExecRefused);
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
        return refuse(*ctx.err, "EXEC", "no-seat", "unknown seat", kExitExecRefused);
    }
    vault::PqIdentity id;
    if (!load_identity_for_seat(store, seat, key_file, id, reason, detail)) {
        return refuse(*ctx.err, "EXEC", reason, detail, kExitExecRefused);
    }
    std::map<std::string, vault::SecretBytes> all_secrets;
    if (!load_seat_all_secrets(store, store_dir, seat, *rec, id, all_secrets, reason, detail)) {
        return refuse(*ctx.err, "EXEC", reason, detail, kExitExecRefused);
    }
    std::vector<std::string> all_seat_names;
    all_seat_names.reserve(all_secrets.size());
    for (const auto& kv : all_secrets) {
        all_seat_names.push_back(kv.first);
    }
    std::vector<std::pair<std::string, vault::SecretBytes>> injected;
    injected.reserve(only_names.size());
    for (const auto& name : only_names) {
        const auto it = all_secrets.find(name);
        if (it == all_secrets.end() || it->second.empty()) {
            return refuse(*ctx.err, "EXEC", "no-name", "secret unavailable or empty: " + name, kExitExecRefused);
        }
        injected.emplace_back(name, it->second);
    }
    if (!ctx.exec_runner) {
        return refuse(*ctx.err, "EXEC", "other", "no exec runner configured", kExitExecRefused);
    }
    ExecInvocation inv;
    inv.argv = std::move(cmd_argv);
    inv.child_env = build_clean_child_env(ctx.env, all_seat_names, injected);
    inv.capture_output = false;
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
            return refuse(*ctx.err, "REKEY", "other",
                          "unknown flag (argc=" + std::to_string(args.size()) + ")");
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

int run_registry_helper(vault::VaultStore& store, const std::string& store_dir,
                        const std::string& seat, const std::string& key_file,
                        const std::string& pg_dsn, const std::string& actor,
                        const std::string& password_secret, int timeout_seconds,
                        const std::vector<std::string>& rargs, CliContext& ctx,
                        bool json_output) {
    const std::string verb_tag = json_output ? "MCP" : "REGISTRY";
    if (!vault::is_valid_seat_name(seat)) {
        return refuse(*ctx.err, verb_tag, "no-seat", "missing or invalid --as seat");
    }
    const vault::SeatRecord* rec = store.find_seat(seat);
    if (rec == nullptr) {
        return refuse(*ctx.err, verb_tag, "no-seat", "unknown seat");
    }
    std::string perm_err;
    if (!check_registry_args(rargs, rec->is_admin, perm_err)) {
        return refuse(*ctx.err, verb_tag, "other", perm_err);
    }
    vault::PqIdentity id;
    std::string reason, detail;
    if (!load_identity_for_seat(store, seat, key_file, id, reason, detail)) {
        return refuse(*ctx.err, verb_tag, reason, detail);
    }
    std::map<std::string, vault::SecretBytes> all_secrets;
    if (!load_seat_all_secrets(store, store_dir, seat, *rec, id, all_secrets, reason, detail)) {
        return refuse(*ctx.err, verb_tag, reason, detail);
    }
    const std::string pwd_name = password_secret.empty() ? std::string("NOVA_PG_PASSWORD") : password_secret;
    if (!is_valid_env_name(pwd_name) || is_blocked_identity_env(pwd_name)) {
        return refuse(*ctx.err, verb_tag, "no-name", "invalid password secret name");
    }
    const auto pit = all_secrets.find(pwd_name);
    if (pit == all_secrets.end() || pit->second.empty()) {
        return refuse(*ctx.err, verb_tag, "no-name", "registry password secret unavailable: " + pwd_name);
    }
    if (!ctx.exec_runner) {
        return refuse(*ctx.err, verb_tag, "other", "no exec runner configured");
    }

    std::vector<std::string> all_seat_names;
    all_seat_names.reserve(all_secrets.size());
    for (const auto& kv : all_secrets) all_seat_names.push_back(kv.first);

    std::vector<std::pair<std::string, vault::SecretBytes>> injected;
    injected.emplace_back(pwd_name, pit->second);

    vault::RedactorConfig rcfg;
    rcfg.min_secret_len = 1;
    vault::Redactor redactor(rcfg);
    redactor.add_secret(pwd_name, pit->second);

    ExecInvocation inv;
    inv.argv.push_back("nova-config");
    for (const auto& a : rargs) inv.argv.push_back(a);
    inv.child_env = build_clean_child_env(ctx.env, all_seat_names, injected);
    if (!pg_dsn.empty()) inv.child_env["NOVA_PG_DSN"] = pg_dsn;
    inv.child_env["NOVA_ACTOR"] = actor.empty() ? rec->ai_name : actor;
    inv.capture_output = true;
    inv.timeout_seconds = timeout_seconds > 0
                              ? std::min(timeout_seconds, kStoreExecMaxTimeoutSeconds)
                              : kStoreExecDefaultTimeoutSeconds;

    ExecOutcome out = ctx.exec_runner(inv);
    for (auto& kv : inv.child_env) {
        vault::wipe_memory(kv.second.data(), kv.second.size());
    }
    if (out.timed_out) {
        out.captured_stderr += "\nnexus_secrets registry: stopped after " +
                               std::to_string(inv.timeout_seconds) + " s (timeoutSeconds)\n";
    }
    const std::string clean_out = redact_captured_stream(out.captured_stdout, out.dropped_stdout, redactor, injected);
    const std::string clean_err = redact_captured_stream(out.captured_stderr, out.dropped_stderr, redactor, injected);

    if (json_output) {
        *ctx.out << "{\"ok\":" << (out.exit_code == 0 ? "true" : "false")
                 << ",\"exit_code\":" << out.exit_code
                 << ",\"stdout\":\"" << json_escape(clean_out)
                 << "\",\"stderr\":\"" << json_escape(clean_err) << "\"}\n";
    } else {
        *ctx.out << clean_out;
        *ctx.err << clean_err;
    }
    return out.exit_code == 0 ? kExitOk : out.exit_code;
}

int cmd_registry(const std::vector<std::string>& args, CliContext& ctx) {
    std::string store_dir = default_store_dir(ctx.env);
    std::string seat = default_seat(ctx.env);
    std::string key_file = env_or(ctx.env, "NOVA_SECRETS_KEY");
    std::string pg_dsn = env_or(ctx.env, "NOVA_PG_DSN");
    std::string actor;
    std::string password_secret = "NOVA_PG_PASSWORD";
    int timeout_seconds = kStoreExecDefaultTimeoutSeconds;
    std::vector<std::string> rargs;

    for (std::size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "--") {
            for (std::size_t j = i + 1; j < args.size(); ++j) rargs.push_back(args[j]);
            break;
        } else if (args[i] == "-h" || args[i] == "--help") {
            *ctx.out << usage_text("registry");
            return kExitOk;
        } else if (args[i] == "--store" && i + 1 < args.size()) {
            store_dir = args[++i];
        } else if (args[i] == "--as" && i + 1 < args.size()) {
            seat = args[++i];
        } else if (args[i] == "--key" && i + 1 < args.size()) {
            key_file = args[++i];
        } else if (args[i] == "--pg" && i + 1 < args.size()) {
            pg_dsn = args[++i];
        } else if (args[i] == "--actor" && i + 1 < args.size()) {
            actor = args[++i];
        } else if (args[i] == "--password-secret" && i + 1 < args.size()) {
            password_secret = args[++i];
        } else if (args[i] == "--timeout" && i + 1 < args.size()) {
            try {
                timeout_seconds = std::stoi(args[++i]);
            } catch (...) {
                return refuse(*ctx.err, "REGISTRY", "other", "invalid --timeout value");
            }
        } else {
            return refuse(*ctx.err, "REGISTRY", "other",
                          "unknown flag (argc=" + std::to_string(args.size()) + ")");
        }
    }
    if (store_dir.empty() || has_path_traversal(store_dir) || !fs::exists(store_dir)) {
        return refuse(*ctx.err, "REGISTRY", "no-store", "store not found");
    }
    vault::VaultStore store(store_dir);
    if (const vault::Status st = store.load(); !st.ok()) {
        return refuse(*ctx.err, "REGISTRY", "other", st.format());
    }
    return run_registry_helper(store, store_dir, seat, key_file, pg_dsn, actor, password_secret,
                               timeout_seconds, rargs, ctx, false);
}

int cmd_import(const std::vector<std::string>& args, CliContext& ctx) {
    std::string store_dir = default_store_dir(ctx.env);
    std::string seat = default_seat(ctx.env);
    std::string key_file = env_or(ctx.env, "NOVA_SECRETS_KEY");
    std::string from_file;
    std::string age_key_file;
    std::string format = "auto";

    for (std::size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "-h" || args[i] == "--help") {
            *ctx.out << usage_text("import");
            return kExitOk;
        } else if (args[i] == "--store" && i + 1 < args.size()) {
            store_dir = args[++i];
        } else if (args[i] == "--as" && i + 1 < args.size()) {
            seat = args[++i];
        } else if (args[i] == "--key" && i + 1 < args.size()) {
            key_file = args[++i];
        } else if (args[i] == "--from" && i + 1 < args.size()) {
            from_file = args[++i];
        } else if (args[i] == "--age-key" && i + 1 < args.size()) {
            age_key_file = args[++i];
        } else if (args[i] == "--format" && i + 1 < args.size()) {
            format = args[++i];
        } else {
            return refuse(*ctx.err, "IMPORT", "other",
                          "unknown flag (argc=" + std::to_string(args.size()) + ")");
        }
    }

    if (from_file.empty() || has_path_traversal(from_file)) {
        return refuse(*ctx.err, "IMPORT", "other", "missing or invalid --from path");
    }
    if (store_dir.empty() || has_path_traversal(store_dir) || !fs::exists(store_dir)) {
        return refuse(*ctx.err, "IMPORT", "no-store", "store not found");
    }
    if (!vault::is_valid_seat_name(seat)) {
        return refuse(*ctx.err, "IMPORT", "no-seat", "missing or invalid --as seat");
    }
    if (format != "auto" && format != "sops" && format != "age" && format != "kv") {
        return refuse(*ctx.err, "IMPORT", "other", "invalid --format (use auto|sops|age|kv)");
    }

    vault::VaultStore store(store_dir);
    if (const vault::Status st = store.load(); !st.ok()) {
        return refuse(*ctx.err, "IMPORT", "other", st.format());
    }
    if (store.find_seat(seat) == nullptr) {
        return refuse(*ctx.err, "IMPORT", "no-seat", "unknown seat");
    }
    vault::PqIdentity id;
    std::string reason, detail;
    if (!load_identity_for_seat(store, seat, key_file, id, reason, detail)) {
        return refuse(*ctx.err, "IMPORT", reason, detail);
    }

    vault::SecretBytes raw_doc;
    if (const vault::Status rs = vault::fs::secure_read_file(from_file, 4u * 1024u * 1024u, raw_doc, false); !rs.ok()) {
        return refuse(*ctx.err, "IMPORT", "other", rs.format());
    }
    const std::string_view doc_view = raw_doc.view_utf8();

    std::string effective_fmt = format;
    if (effective_fmt == "auto") {
        if (doc_view.find("-----BEGIN AGE ENCRYPTED FILE-----") != std::string_view::npos ||
            (doc_view.find("ENC[") != std::string_view::npos && doc_view.find("sops") != std::string_view::npos)) {
            effective_fmt = "sops";
        } else if (doc_view.rfind("age-encryption.org/v1", 0) == 0) {
            effective_fmt = "age";
        } else {
            effective_fmt = "kv";
        }
    }

    std::map<std::string, vault::SecretBytes> entries;
    if (effective_fmt == "kv") {
        const vault::Status ps = vault::compat::parse_legacy_kv_bundle(doc_view, entries);
        if (!ps.ok()) {
            return refuse(*ctx.err, "IMPORT", "other", ps.format());
        }
    } else {
        if (age_key_file.empty()) {
            return refuse(*ctx.err, "IMPORT", "no-key", "sops/age import requires --age-key <file>");
        }
        vault::SecretBytes age_key_raw;
        std::string kerr;
        if (!read_key_file_secure(age_key_file, age_key_raw, kerr)) {
            return refuse(*ctx.err, "IMPORT", "no-key", kerr);
        }
        // Extract the first non-comment line from age key file.
        std::string age_secret_line;
        {
            std::istringstream iss{std::string(age_key_raw.view_utf8())};
            std::string l;
            while (std::getline(iss, l)) {
                const std::string t = trim_copy(l);
                vault::wipe_memory(l.data(), l.size());
                if (t.empty() || t[0] == '#') continue;
                age_secret_line = t;
                break;
            }
        }
        const bool is_pq_age_key = (age_secret_line.rfind("AGE-SECRET-KEY-PQ-1", 0) == 0);
        const bool is_pq_sops_doc = (doc_view.find("age1pq1") != std::string_view::npos);

        if (effective_fmt == "sops" && (is_pq_age_key || is_pq_sops_doc)) {
            // Post-quantum age1pq1 SOPS store: decrypt via sops -d using the verified 0600 age key file.
            if (!ctx.exec_runner) {
                vault::wipe_memory(age_secret_line.data(), age_secret_line.size());
                return refuse(*ctx.err, "IMPORT", "sops", "no exec runner configured for age1pq1 sops import");
            }
            ExecInvocation inv;
            inv.argv = {"sops", "-d", from_file};
            inv.child_env = build_clean_child_env(ctx.env, {}, {});
            inv.child_env["SOPS_AGE_KEY_FILE"] = age_key_file;
            inv.capture_output = true;
            inv.timeout_seconds = 60;
            ExecOutcome out = ctx.exec_runner(inv);
            for (auto& kv : inv.child_env) {
                vault::wipe_memory(kv.second.data(), kv.second.size());
            }
            vault::wipe_memory(age_secret_line.data(), age_secret_line.size());
            if (out.exit_code != 0) {
                vault::wipe_memory(out.captured_stdout.data(), out.captured_stdout.size());
                return refuse(*ctx.err, "IMPORT", "sops", "sops decrypt failed for age1pq1 store");
            }
            const vault::Status ps = vault::compat::parse_legacy_kv_bundle(out.captured_stdout, entries);
            vault::wipe_memory(out.captured_stdout.data(), out.captured_stdout.size());
            if (!ps.ok()) {
                return refuse(*ctx.err, "IMPORT", "other", ps.format());
            }
        } else if (effective_fmt == "sops") {
            const vault::Status is = vault::compat::import_sops_classic(doc_view, age_secret_line, entries);
            vault::wipe_memory(age_secret_line.data(), age_secret_line.size());
            if (!is.ok()) {
                return refuse(*ctx.err, "IMPORT", "sops", is.format());
            }
        } else {
            vault::SecretBytes plain;
            const vault::Status ds = vault::compat::decrypt_age_v1_classic(doc_view, age_secret_line, plain);
            vault::wipe_memory(age_secret_line.data(), age_secret_line.size());
            if (!ds.ok()) {
                return refuse(*ctx.err, "IMPORT", "sops", ds.format());
            }
            const vault::Status ps = vault::compat::parse_legacy_kv_bundle(plain.view_utf8(), entries);
            if (!ps.ok()) {
                return refuse(*ctx.err, "IMPORT", "other", ps.format());
            }
        }
    }

    // Filter out any blocked identity env names before migrating.
    for (auto it = entries.begin(); it != entries.end();) {
        if (!is_valid_env_name(it->first) || is_blocked_identity_env(it->first)) {
            it = entries.erase(it);
        } else {
            ++it;
        }
    }
    if (entries.empty()) {
        return refuse(*ctx.err, "IMPORT", "no-name", "no valid secret entries found to import");
    }

    std::size_t imported = 0;
    const vault::Status mst = vault::compat::migrate_entries_to_pq_vault(store, seat, id, entries, &imported);
    if (!mst.ok()) {
        return refuse(*ctx.err, "IMPORT", "other", mst.format());
    }
    *ctx.out << "SECRETS IMPORT OK as=" << seat << " imported=" << imported << "\n";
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
            return refuse(*ctx.err, "MCP", "other",
                          "unknown flag (argc=" + std::to_string(args.size()) + ")");
        }
    }
    if (ctx.in == nullptr) {
        return refuse(*ctx.err, "MCP", "other", "no stdin available");
    }
    constexpr std::size_t kMaxMcpRequestBytes = 65536;
    std::string req;
    req.reserve(1024);
    char buf[4096];
    while (ctx.in->good() && req.size() <= kMaxMcpRequestBytes) {
        ctx.in->read(buf, sizeof(buf));
        const std::streamsize got = ctx.in->gcount();
        if (got <= 0) break;
        const std::size_t take =
            std::min<std::size_t>(static_cast<std::size_t>(got), kMaxMcpRequestBytes + 1 - req.size());
        req.append(buf, take);
    }
    if (req.size() > kMaxMcpRequestBytes) {
        return refuse(*ctx.err, "MCP", "other", "mcp-call request exceeds 65536 bytes");
    }

    JsonValue root;
    JsonParser parser(req);
    if (!parser.parse(root) || root.kind != JsonValue::Kind::Object) {
        return refuse(*ctx.err, "MCP", "other", "invalid JSON request object");
    }
    for (const auto& kv : root.obj_val) {
        const std::string& k = kv.first;
        if (k != "action" && k != "args" && k != "command" && k != "cwd" &&
            k != "only" && k != "passwordSecret" && k != "timeoutSeconds") {
            return refuse(*ctx.err, "MCP", "other", "unknown field in mcp-call request");
        }
    }
    std::string action;
    if (!json_get_string(root, "action", action, true) || action.empty()) {
        return refuse(*ctx.err, "MCP", "other", "missing or non-string top-level action");
    }

    if (store_dir.empty() || has_path_traversal(store_dir) || !fs::exists(store_dir)) {
        return refuse(*ctx.err, "MCP", "no-store", "store not found");
    }
    vault::VaultStore store(store_dir);
    if (const vault::Status st = store.load(); !st.ok()) {
        return refuse(*ctx.err, "MCP", "other", st.format());
    }
    if (action == "seat_list" || action == "seat list") {
        *ctx.out << "{\"ok\":true,\"seats\":[";
        const auto seats = store.list_seats();
        for (std::size_t i = 0; i < seats.size(); ++i) {
            if (i > 0) *ctx.out << ",";
            *ctx.out << "\"" << json_escape(seats[i].seat) << "\"";
        }
        *ctx.out << "]}\n";
        return kExitOk;
    }
    if (action == "registry") {
        std::vector<std::string> rargs;
        if (!json_get_string_array(root, "args", rargs, true)) {
            return refuse(*ctx.err, "MCP", "other", "registry requires string array args");
        }
        int timeout_seconds = kStoreExecDefaultTimeoutSeconds;
        if (!json_get_int(root, "timeoutSeconds", timeout_seconds)) {
            return refuse(*ctx.err, "MCP", "other", "invalid timeoutSeconds");
        }
        std::string pg_dsn = env_or(ctx.env, "NOVA_PG_DSN");
        std::string password_secret = "NOVA_PG_PASSWORD";
        if (!json_get_string(root, "passwordSecret", password_secret, false)) {
            return refuse(*ctx.err, "MCP", "other", "invalid passwordSecret");
        }
        return run_registry_helper(store, store_dir, seat, key_file, pg_dsn, {}, password_secret,
                                   timeout_seconds, rargs, ctx, true);
    }

    if (!vault::is_valid_seat_name(seat)) {
        return refuse(*ctx.err, "MCP", "no-seat", "missing or invalid --as seat");
    }
    const vault::SeatRecord* rec = store.find_seat(seat);
    if (rec == nullptr) {
        return refuse(*ctx.err, "MCP", "no-seat", "unknown seat");
    }
    vault::PqIdentity id;
    std::string reason, detail;
    if (!load_identity_for_seat(store, seat, key_file, id, reason, detail)) {
        return refuse(*ctx.err, "MCP", reason, detail);
    }
    if (action == "names") {
        std::map<std::string, vault::SecretBytes> all_secrets;
        if (!load_seat_all_secrets(store, store_dir, seat, *rec, id, all_secrets, reason, detail)) {
            return refuse(*ctx.err, "MCP", reason, detail);
        }
        *ctx.out << "{\"ok\":true,\"names\":[";
        bool first = true;
        for (const auto& kv : all_secrets) {
            if (!is_valid_env_name(kv.first) || is_blocked_identity_env(kv.first)) continue;
            if (!first) *ctx.out << ",";
            first = false;
            *ctx.out << "\"" << json_escape(kv.first) << "\"";
        }
        *ctx.out << "]}\n";
        return kExitOk;
    }
    if (action == "exec") {
        std::vector<std::string> only_names;
        std::vector<std::string> cmd;
        std::string cwd;
        int timeout_seconds = kStoreExecDefaultTimeoutSeconds;
        if (!json_get_string_array(root, "only", only_names, true) ||
            !json_get_string_array(root, "command", cmd, true) ||
            !json_get_string(root, "cwd", cwd, false) ||
            !json_get_int(root, "timeoutSeconds", timeout_seconds)) {
            return refuse(*ctx.err, "MCP", "no-command",
                          "exec requires valid only, command arrays and optional cwd/timeoutSeconds",
                          kExitExecRefused);
        }
        if (only_names.empty() || only_names.size() > 64 || cmd.empty() || cmd.size() > 4096 || cmd[0].empty()) {
            return refuse(*ctx.err, "MCP", "no-command", "exec requires non-empty only and command arrays",
                          kExitExecRefused);
        }
        if (!cwd.empty() && has_path_traversal(cwd)) {
            return refuse(*ctx.err, "MCP", "other", "invalid cwd in mcp exec", kExitExecRefused);
        }
        std::map<std::string, vault::SecretBytes> all_secrets;
        if (!load_seat_all_secrets(store, store_dir, seat, *rec, id, all_secrets, reason, detail)) {
            return refuse(*ctx.err, "MCP", reason, detail, kExitExecRefused);
        }
        std::vector<std::string> all_seat_names;
        all_seat_names.reserve(all_secrets.size());
        for (const auto& kv : all_secrets) all_seat_names.push_back(kv.first);

        std::set<std::string> seen;
        std::vector<std::pair<std::string, vault::SecretBytes>> injected;
        vault::RedactorConfig rcfg;
        rcfg.min_secret_len = 1;
        vault::Redactor redactor(rcfg);
        for (const auto& n : only_names) {
            if (!is_valid_env_name(n) || is_blocked_identity_env(n) || !seen.insert(n).second) {
                return refuse(*ctx.err, "MCP", "no-name", "invalid or duplicate secret name", kExitExecRefused);
            }
            const auto it = all_secrets.find(n);
            if (it == all_secrets.end() || it->second.empty()) {
                return refuse(*ctx.err, "MCP", "no-name", "secret unavailable: " + n, kExitExecRefused);
            }
            redactor.add_secret(n, it->second);
            injected.emplace_back(n, it->second);
        }
        if (!ctx.exec_runner) {
            return refuse(*ctx.err, "MCP", "other", "no exec runner configured", kExitExecRefused);
        }
        ExecInvocation inv;
        inv.argv = std::move(cmd);
        inv.cwd = std::move(cwd);
        inv.child_env = build_clean_child_env(ctx.env, all_seat_names, injected);
        inv.capture_output = true;
        inv.timeout_seconds = timeout_seconds > 0
                                  ? std::min(timeout_seconds, kStoreExecMaxTimeoutSeconds)
                                  : kStoreExecDefaultTimeoutSeconds;

        ExecOutcome out = ctx.exec_runner(inv);
        for (auto& kv : inv.child_env) {
            vault::wipe_memory(kv.second.data(), kv.second.size());
        }
        if (out.timed_out) {
            out.captured_stderr += "\nnexus_secrets exec: stopped after " +
                                   std::to_string(inv.timeout_seconds) + " s (timeoutSeconds)\n";
        }
        const std::string clean_out = redact_captured_stream(out.captured_stdout, out.dropped_stdout, redactor, injected);
        const std::string clean_err = redact_captured_stream(out.captured_stderr, out.dropped_stderr, redactor, injected);
        *ctx.out << "{\"ok\":" << (out.exit_code == 0 ? "true" : "false")
                 << ",\"exit_code\":" << out.exit_code
                 << ",\"stdout\":\"" << json_escape(clean_out)
                 << "\",\"stderr\":\"" << json_escape(clean_err) << "\"}\n";
        return out.exit_code == 0 ? kExitOk : out.exit_code;
    }
    return refuse(*ctx.err, "MCP", "other", "unsupported mcp-call action");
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
    const std::vector<std::string>& seat_secret_names,
    const std::vector<std::pair<std::string, vault::SecretBytes>>& injected) {
    std::set<std::string> drop(seat_secret_names.begin(), seat_secret_names.end());
    std::map<std::string, std::string> clean;
    for (const auto& kv : ambient_env) {
        if (is_blocked_identity_env(kv.first)) continue;
        if (drop.count(kv.first) > 0) continue;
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

std::vector<std::string> expand_eq_flags(const std::vector<std::string>& raw_args) {
    std::vector<std::string> out;
    out.reserve(raw_args.size());
    bool after_dashdash = false;
    for (const std::string& arg : raw_args) {
        if (after_dashdash) {
            out.push_back(arg);
            continue;
        }
        if (arg == "--") {
            after_dashdash = true;
            out.push_back(arg);
            continue;
        }
        if (arg.size() > 3 && arg[0] == '-' && arg[1] == '-') {
            const std::size_t eq = arg.find('=', 2);
            if (eq != std::string::npos) {
                out.push_back(arg.substr(0, eq));
                out.push_back(arg.substr(eq + 1));
                continue;
            }
        }
        out.push_back(arg);
    }
    return out;
}

int run_cli(const std::vector<std::string>& raw_args, CliContext& ctx) {
    std::ostringstream sink_out, sink_err;
    if (ctx.out == nullptr) ctx.out = &sink_out;
    if (ctx.err == nullptr) ctx.err = &sink_err;
    const std::vector<std::string> args = expand_eq_flags(raw_args);
    if (args.empty() || args[0] == "-h" || args[0] == "--help") {
        *ctx.out << usage_text();
        return kExitOk;
    }
    if (args[0] == "help") {
        if (args.size() == 1) {
            *ctx.out << usage_text();
            return kExitOk;
        }
        std::string topic;
        for (std::size_t i = 1; i < args.size(); ++i) {
            if (i > 1) topic += ' ';
            topic += args[i];
        }
        if (topic == "init" || topic == "seat" || topic == "seat add" || topic == "seat list" ||
            topic == "seat remove" || topic == "set" || topic == "grant" || topic == "names" ||
            topic == "exec" || topic == "rekey" || topic == "registry" || topic == "import" ||
            topic == "mcp-call") {
            *ctx.out << usage_text(topic);
            return kExitOk;
        }
        return refuse(*ctx.err, "CLI", "other", "unknown help topic");
    }
    const std::string& verb = args[0];
    if (verb == "init") return cmd_init(args, ctx);
    if (verb == "seat") return cmd_seat(args, ctx);
    if (verb == "set") return cmd_set(args, ctx);
    if (verb == "grant") return cmd_grant(args, ctx);
    if (verb == "names") return cmd_names(args, ctx);
    if (verb == "exec") return cmd_exec(args, ctx);
    if (verb == "rekey") return cmd_rekey(args, ctx);
    if (verb == "registry") return cmd_registry(args, ctx);
    if (verb == "import") return cmd_import(args, ctx);
    if (verb == "mcp-call") return cmd_mcp_call(args, ctx);
    return refuse(*ctx.err, "CLI", "other",
                  "unknown verb (argc=" + std::to_string(args.size()) + ")");
}

}  // namespace nexus::tools::secrets
