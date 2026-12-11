#include "nexus/vault/cli.h"

#include <cerrno>
#include <cstdlib>
#include <filesystem>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "nexus/vault/compat.h"
#include "nexus/vault/format.h"
#include "nexus/vault/fs.h"
#include "nexus/vault/types.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::vault {
namespace {

Status write_private_key_exclusive(const std::string& path, const void* data, std::size_t size) {
#if defined(_WIN32)
    const int fd = ::_open(path.c_str(), _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY, _S_IREAD | _S_IWRITE);
    if (fd < 0) {
        if (errno == EEXIST) {
            return Status::fail(ErrorCode::io_error,
                                "refusing to overwrite existing key file '" + path + "'",
                                {}, {}, {}, "remove the existing file or choose a new -o path");
        }
        return Status::fail(ErrorCode::io_error, "failed to create key file '" + path + "'");
    }
    const auto* p = static_cast<const unsigned char*>(data);
    std::size_t off = 0;
    while (off < size) {
        const unsigned int chunk = static_cast<unsigned int>(std::min<std::size_t>(size - off, 1u << 20));
        const int n = ::_write(fd, p + off, chunk);
        if (n <= 0) {
            ::_close(fd);
            ::_unlink(path.c_str());
            return Status::fail(ErrorCode::io_error, "failed writing key file '" + path + "'");
        }
        off += static_cast<std::size_t>(n);
    }
    ::_commit(fd);
    ::_close(fd);
    return Status{};
#else
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) {
        if (errno == EEXIST) {
            return Status::fail(ErrorCode::io_error,
                                "refusing to overwrite existing key file '" + path + "'",
                                {}, {}, {}, "remove the existing file or choose a new -o path");
        }
        return Status::fail(ErrorCode::io_error, "failed to create key file '" + path + "'");
    }
    const auto* p = static_cast<const unsigned char*>(data);
    std::size_t off = 0;
    while (off < size) {
        const ssize_t n = ::write(fd, p + off, size - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            ::close(fd);
            ::unlink(path.c_str());
            return Status::fail(ErrorCode::io_error, "failed writing key file '" + path + "'");
        }
        off += static_cast<std::size_t>(n);
    }
    if (::fsync(fd) != 0) {
        ::close(fd);
        ::unlink(path.c_str());
        return Status::fail(ErrorCode::io_error, "failed syncing key file '" + path + "'");
    }
    ::close(fd);
    return Status{};
#endif
}

std::filesystem::path resolve_canonical_vault_path(const std::string& p) {
    std::error_code ec;
    const std::filesystem::path fp(p);
    const std::filesystem::path canon = std::filesystem::weakly_canonical(fp, ec);
    return ec ? fp.lexically_normal() : canon;
}

bool is_live_vault_seat_path(const std::string& p, std::filesystem::path* out_canon = nullptr) {
    if (p.empty()) return false;
    const std::filesystem::path canon = resolve_canonical_vault_path(p);
    if (out_canon != nullptr) *out_canon = canon;
    const std::filesystem::path parent = canon.parent_path();
    const std::filesystem::path grandparent = parent.parent_path();
    std::error_code ec;
    if (!grandparent.empty() && std::filesystem::exists(grandparent / "registry.nvmeta", ec)) return true;
    if (!parent.empty() && std::filesystem::exists(parent / "registry.nvmeta", ec)) return true;
    for (const auto& comp : parent) {
        if (comp == "seats") return true;
    }
    return false;
}

bool contains_pem_marker(std::string_view text) {
    return text.find("-----BEGIN ") != std::string_view::npos;
}




constexpr std::size_t kMaxKeyFileBytes = 64u * 1024u;
constexpr std::size_t kMaxVaultFileBytes = 16u * 1024u * 1024u;

void write_usage(std::ostream& os) {
    os << "usage: nexus-vault <command> [options]\n"
       << "commands:\n"
       << "  keygen       [-o <keyfile> | -y <keyfile>] [--hrp <nxpq|age1pq>]\n"
       << "  seal         --seat <seat> --recipient <pq> [--in <kv-file>] --out <out.nv2>\n"
       << "  unseal       --seat <seat> --key <keyfile> --in <in.nv2> [--only <name>] [--format <names|kv|json>]\n"
       << "  inspect      --in <in.nv2>\n"
       << "  rekey        --seat <seat> --key <keyfile> --in <in.nv2> [--out <out.nv2>] --recipient <pq>\n"
       << "  import-sops  --in <sops.yaml> --age-key <age.key> --seat <seat> --recipient <pq> --out <out.nv2>\n"
       << "  import-age   --in <legacy.age> --age-key <age.key> --seat <seat> --recipient <pq> --out <out.nv2>\n"
       << "  help\n";
}

void split_recipients(std::string_view spec, std::vector<std::string>& out) {
    std::size_t pos = 0;
    while (pos <= spec.size()) {
        std::size_t comma = spec.find(',', pos);
        if (comma == std::string_view::npos) comma = spec.size();
        std::string_view part = spec.substr(pos, comma - pos);
        while (!part.empty() && (part.front() == ' ' || part.front() == '\t')) part.remove_prefix(1);
        while (!part.empty() && (part.back() == ' ' || part.back() == '\t')) part.remove_suffix(1);
        if (!part.empty()) out.emplace_back(part);
        if (comma == spec.size()) break;
        pos = comma + 1;
    }
}

Status read_stream_secret(std::istream* in, std::size_t max_bytes, SecretBytes& out) {
    if (!in) {
        return Status::fail(ErrorCode::invalid_argument, "no input stream available");
    }
    std::vector<std::uint8_t> buf;
    char chunk[4096];
    while (in->good()) {
        in->read(chunk, static_cast<std::streamsize>(sizeof(chunk)));
        const std::streamsize n = in->gcount();
        if (n <= 0) break;
        if (buf.size() + static_cast<std::size_t>(n) > max_bytes) {
            wipe_memory(buf.data(), buf.size());
            wipe_memory(chunk, sizeof(chunk));
            return Status::fail(ErrorCode::invalid_argument, "stdin input exceeds maximum vault size");
        }
        const auto* u = reinterpret_cast<const std::uint8_t*>(chunk);
        buf.insert(buf.end(), u, u + static_cast<std::size_t>(n));
    }
    wipe_memory(chunk, sizeof(chunk));
    out = SecretBytes(std::move(buf));
    return Status::success();
}

Status read_vault_blob(const std::string& path, std::vector<std::uint8_t>& blob_out) {
    SecretBytes raw;
    if (const Status s = fs::secure_read_file(path, kMaxVaultFileBytes, raw, false); !s.ok()) {
        return s;
    }
    blob_out.assign(raw.data(), raw.data() + raw.size());
    return Status::success();
}

Status load_pq_keyfile(const std::string& path, PqIdentity& out) {
    SecretBytes raw;
    if (const Status s = fs::secure_read_file(path, kMaxKeyFileBytes, raw, true); !s.ok()) {
        return s;
    }
    return decode_private_identity(raw.view_utf8(), out);
}

Status validate_secret_names(const std::map<std::string, SecretBytes>& entries) {
    for (const auto& kv : entries) {
        if (!is_valid_secret_name(kv.first)) {
            return Status::fail(ErrorCode::invalid_argument, "invalid secret name: " + kv.first);
        }
    }
    return Status::success();
}

std::string json_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20u) {
                static constexpr char kHex[] = "0123456789abcdef";
                out += "\\u00";
                out.push_back(kHex[(c >> 4) & 0x0Fu]);
                out.push_back(kHex[c & 0x0Fu]);
            } else {
                out.push_back(static_cast<char>(c));
            }
            break;
        }
    }
    return out;
}

int fail_status(std::ostream& err, const Status& s, int exit_code = 1) {
    err << "nexus-vault: " << s.format() << "\n";
    return exit_code;
}

int cmd_keygen(const std::vector<std::string>& args, CliIo& io, const CliOptions& opts) {
    std::string out_path;
    std::string pub_from_path;
    std::string hrp = "nxpq";

    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i];
        if (a == "-o" || a == "--output") {
            if (i + 1 >= args.size()) {
                *io.err << "nexus-vault keygen: missing path after " << a << "\n";
                return 2;
            }
            out_path = args[++i];
        } else if (a == "-y" || a == "--public") {
            if (i + 1 >= args.size()) {
                *io.err << "nexus-vault keygen: missing keyfile after " << a << "\n";
                return 2;
            }
            pub_from_path = args[++i];
        } else if (a == "--hrp") {
            if (i + 1 >= args.size()) {
                *io.err << "nexus-vault keygen: missing HRP after --hrp\n";
                return 2;
            }
            hrp = args[++i];
        } else if (a == "-pq=false" || a == "--pq=false" || a == "--classical") {
            return fail_status(
                *io.err,
                Status::fail(ErrorCode::classical_recipient_refused,
                             "classical-only age key generation is refused; Nexus v2 vault is post-quantum only",
                             {}, "nxpq1... or age1pq1...", a,
                             "omit -pq=false / --classical to generate a hybrid ML-KEM-768+X25519 identity"),
                2);
        } else if (a == "-pq" || a == "-pq=true" || a == "--pq" || a == "--pq=true") {
            // Post-quantum hybrid is always on.
        } else if (a == "-h" || a == "--help") {
            write_usage(*io.out);
            return 0;
        } else {
            *io.err << "nexus-vault keygen: unknown option '" << a << "'\n";
            return 2;
        }
    }

    if (!out_path.empty() && !pub_from_path.empty()) {
        *io.err << "nexus-vault keygen: -o and -y cannot be combined\n";
        return 2;
    }

    if (!pub_from_path.empty()) {
        PqIdentity id;
        if (const Status s = load_pq_keyfile(pub_from_path, id); !s.ok()) {
            return fail_status(*io.err, s, 1);
        }
        *io.out << id.pub.bech32 << "\n";
        return 0;
    }

    if (hrp != "nxpq" && hrp != "age1pq") {
        return fail_status(
            *io.err,
            Status::fail(ErrorCode::classical_recipient_refused,
                         "unsupported or classical HRP '" + hrp + "'",
                         {}, "nxpq or age1pq", hrp,
                         "pass --hrp nxpq or --hrp age1pq"),
            2);
    }

    PqIdentity id;
    Status gs = opts.deterministic_seed.has_value()
                    ? identity_from_seed(opts.deterministic_seed->data(), id, hrp)
                    : generate_pq_identity(id, hrp);
    if (!gs.ok()) {
        return fail_status(*io.err, gs, 1);
    }

    std::string encoded = encode_private_identity(id);
    if (!out_path.empty()) {
        const Status ws = write_private_key_exclusive(out_path, encoded.data(), encoded.size());
        wipe_memory(encoded.data(), encoded.size());
        if (!ws.ok()) {
            return fail_status(*io.err, ws, 1);
        }
        *io.out << "Public key: " << id.pub.bech32 << "\n";
        return 0;
    }

    *io.out << encoded;
    wipe_memory(encoded.data(), encoded.size());
    return 0;
}

int cmd_seal(const std::vector<std::string>& args, CliIo& io) {
    std::string seat;
    std::string in_path;
    std::string out_path;
    std::vector<std::string> recipients;
    std::vector<std::pair<std::string, std::string>> value_files;
    std::string pending_name;

    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i];
        if (a == "--seat" || a == "--as") {
            if (i + 1 >= args.size()) {
                *io.err << "nexus-vault seal: missing value after " << a << "\n";
                return 2;
            }
            seat = args[++i];
        } else if (a == "--recipient" || a == "-r" || a == "--age") {
            if (i + 1 >= args.size()) {
                *io.err << "nexus-vault seal: missing value after " << a << "\n";
                return 2;
            }
            split_recipients(args[++i], recipients);
        } else if (a == "--in" || a == "-i") {
            if (i + 1 >= args.size()) {
                *io.err << "nexus-vault seal: missing value after " << a << "\n";
                return 2;
            }
            in_path = args[++i];
        } else if (a == "--out" || a == "-o") {
            if (i + 1 >= args.size()) {
                *io.err << "nexus-vault seal: missing value after " << a << "\n";
                return 2;
            }
            out_path = args[++i];
        } else if (a == "--set") {
            *io.err << "nexus-vault seal: --set NAME=VALUE is removed (secrets on argv leak via ps/shell history); "
                       "use --name NAME --value-file PATH or --name NAME (stdin)\n";
            return 2;
        } else if (a == "--name") {
            if (i + 1 >= args.size()) {
                *io.err << "nexus-vault seal: missing value after --name\n";
                return 2;
            }
            if (!pending_name.empty()) {
                *io.err << "nexus-vault seal: previous --name was not paired with --value-file\n";
                return 2;
            }
            pending_name = args[++i];
        } else if (a == "--value-file") {
            if (i + 1 >= args.size()) {
                *io.err << "nexus-vault seal: missing path after --value-file\n";
                return 2;
            }
            if (pending_name.empty()) {
                *io.err << "nexus-vault seal: --value-file requires a preceding --name NAME\n";
                return 2;
            }
            value_files.emplace_back(std::move(pending_name), args[++i]);
            pending_name.clear();
        } else {
            *io.err << "nexus-vault seal: unknown option '" << a << "'\n";
            return 2;
        }
    }

    if (seat.empty() || out_path.empty() || recipients.empty()) {
        *io.err << "nexus-vault seal: --seat, --recipient, and --out are required\n";
        return 2;
    }
    const bool has_explicit = !value_files.empty() || !pending_name.empty();
    if (has_explicit && !in_path.empty()) {
        *io.err << "nexus-vault seal: cannot combine --in with --name/--value-file\n";
        return 2;
    }
    if (!is_valid_seat_name(seat)) {
        return fail_status(*io.err, Status::fail(ErrorCode::invalid_argument, "invalid seat name: " + seat), 2);
    }

    std::vector<PqPublicKey> pq_keys;
    if (const Status vs = validate_pq_recipients(recipients, &pq_keys, seat); !vs.ok()) {
        return fail_status(*io.err, vs, 1);
    }

    VaultPayload payload;
    payload.generation = 1;
    if (has_explicit) {
        for (const auto& vf : value_files) {
            SecretBytes raw_val;
            if (const Status rs = fs::secure_read_file(vf.second, kMaxVaultFileBytes, raw_val, false); !rs.ok()) {
                return fail_status(*io.err, rs, 1);
            }
            payload.secrets[vf.first] = std::move(raw_val);
        }
        if (!pending_name.empty()) {
            SecretBytes stdin_val;
            if (const Status rs = read_stream_secret(io.in, kMaxVaultFileBytes, stdin_val); !rs.ok()) {
                return fail_status(*io.err, rs, 1);
            }
            payload.secrets[pending_name] = std::move(stdin_val);
        }
    } else {
        SecretBytes input_raw;
        const Status rs = in_path.empty()
                              ? read_stream_secret(io.in, kMaxVaultFileBytes, input_raw)
                              : fs::secure_read_file(in_path, kMaxVaultFileBytes, input_raw, false);
        if (!rs.ok()) {
            return fail_status(*io.err, rs, 1);
        }
        if (contains_pem_marker(input_raw.view_utf8())) {
            return fail_status(
                *io.err,
                Status::fail(ErrorCode::invalid_argument,
                             "multi-line PEM values are not supported in legacy KV bundles", seat, {}, {},
                             "use --name NAME --value-file PATH or --name NAME (stdin)"),
                1);
        }
        if (const Status ps = compat::parse_legacy_kv_bundle(input_raw.view_utf8(), payload.secrets);
            !ps.ok() || payload.secrets.empty()) {
            // Never echo raw secret bytes from invalid KV lines to stderr.
            const ErrorCode ec = ps.ok() ? ErrorCode::invalid_argument : ps.code;
            return fail_status(
                *io.err,
                Status::fail(ec, "invalid KV bundle syntax (secret contents omitted)", seat, {}, {},
                             "use --name NAME --value-file PATH or --name NAME (stdin) for multi-line or raw values"),
                1);
        }
    }
    if (const Status ns = validate_secret_names(payload.secrets); !ns.ok()) {
        return fail_status(*io.err, ns, 1);
    }

    std::vector<std::uint8_t> blob;
    if (const Status ss = seal_vault_v2(seat, pq_keys, payload, blob, 256); !ss.ok()) {
        return fail_status(*io.err, ss, 1);
    }
    if (const Status ws = fs::durable_replace(out_path, blob.data(), blob.size()); !ws.ok()) {
        return fail_status(*io.err, ws, 1);
    }

    *io.out << "SEAL OK seat=" << seat << " entries=" << payload.secrets.size()
            << " recipients=" << pq_keys.size() << "\n";
    return 0;
}

int cmd_unseal(const std::vector<std::string>& args, CliIo& io) {
    std::string seat;
    std::string key_path;
    std::string in_path;
    std::string only_name;
    std::string format = "names";

    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i];
        if (a == "--seat" || a == "--as") {
            if (i + 1 >= args.size()) {
                *io.err << "nexus-vault unseal: missing value after " << a << "\n";
                return 2;
            }
            seat = args[++i];
        } else if (a == "--key" || a == "-k") {
            if (i + 1 >= args.size()) {
                *io.err << "nexus-vault unseal: missing value after " << a << "\n";
                return 2;
            }
            key_path = args[++i];
        } else if (a == "--in" || a == "-i") {
            if (i + 1 >= args.size()) {
                *io.err << "nexus-vault unseal: missing value after " << a << "\n";
                return 2;
            }
            in_path = args[++i];
        } else if (a == "--only") {
            if (i + 1 >= args.size()) {
                *io.err << "nexus-vault unseal: missing value after --only\n";
                return 2;
            }
            only_name = args[++i];
        } else if (a == "--format") {
            if (i + 1 >= args.size()) {
                *io.err << "nexus-vault unseal: missing value after --format\n";
                return 2;
            }
            format = args[++i];
        } else {
            *io.err << "nexus-vault unseal: unknown option '" << a << "'\n";
            return 2;
        }
    }

    if (seat.empty() || key_path.empty() || in_path.empty()) {
        *io.err << "nexus-vault unseal: --seat, --key, and --in are required\n";
        return 2;
    }
    if (format != "names" && format != "kv" && format != "json" && format != "raw") {
        *io.err << "nexus-vault unseal: --format must be names, kv, json, or raw\n";
        return 2;
    }
    if (format == "raw" && only_name.empty()) {
        *io.err << "nexus-vault unseal: --format raw requires --only NAME\n";
        return 2;
    }

    PqIdentity id;
    if (const Status ks = load_pq_keyfile(key_path, id); !ks.ok()) {
        return fail_status(*io.err, ks, 1);
    }
    std::vector<std::uint8_t> blob;
    if (const Status rs = read_vault_blob(in_path, blob); !rs.ok()) {
        return fail_status(*io.err, rs, 1);
    }

    VaultPayload payload;
    if (const Status os = open_vault_v2(blob, seat, id, payload); !os.ok()) {
        return fail_status(*io.err, os, 1);
    }

    std::vector<std::pair<std::string, std::string_view>> selected;
    if (!only_name.empty()) {
        const auto it = payload.secrets.find(only_name);
        if (it == payload.secrets.end()) {
            return fail_status(
                *io.err,
                Status::fail(ErrorCode::secret_not_found, "secret '" + only_name + "' not found in vault", seat),
                1);
        }
        selected.emplace_back(it->first, it->second.view_utf8());
    } else {
        for (const auto& kv : payload.secrets) {
            selected.emplace_back(kv.first, kv.second.view_utf8());
        }
    }

    if (format == "names") {
        for (const auto& kv : selected) {
            *io.out << kv.first << "\n";
        }
    } else if (format == "kv") {
        for (const auto& kv : selected) {
            *io.out << kv.first << "=" << kv.second << "\n";
        }
    } else if (format == "raw") {
        *io.out << selected.front().second;
    } else {
        *io.out << "{";
        for (std::size_t i = 0; i < selected.size(); ++i) {
            if (i > 0) *io.out << ",";
            *io.out << "\"" << json_escape(selected[i].first) << "\":\"" << json_escape(selected[i].second) << "\"";
        }
        *io.out << "}\n";
    }
    return 0;
}

int cmd_inspect(const std::vector<std::string>& args, CliIo& io) {
    std::string in_path;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i];
        if (a == "--in" || a == "-i") {
            if (i + 1 >= args.size()) {
                *io.err << "nexus-vault inspect: missing value after " << a << "\n";
                return 2;
            }
            in_path = args[++i];
        } else if (in_path.empty() && !a.empty() && a[0] != '-') {
            in_path = a;
        } else {
            *io.err << "nexus-vault inspect: unknown option '" << a << "'\n";
            return 2;
        }
    }
    if (in_path.empty()) {
        *io.err << "nexus-vault inspect: --in <file.nv2> is required\n";
        return 2;
    }

    std::vector<std::uint8_t> blob;
    if (const Status rs = read_vault_blob(in_path, blob); !rs.ok()) {
        return fail_status(*io.err, rs, 1);
    }
    std::string seat;
    std::uint64_t generation = 0;
    std::vector<std::string> recipients;
    if (const Status is = inspect_vault_v2_header(blob, seat, generation, recipients); !is.ok()) {
        return fail_status(*io.err, is, 1);
    }

    *io.out << "seat=" << seat << "\n";
    *io.out << "generation=" << generation << "\n";
    for (const auto& r : recipients) {
        *io.out << "recipient=" << r << "\n";
    }
    return 0;
}

Status write_rekey_output_exclusive(const std::string& out_path, const void* data, std::size_t size,
                                    const std::string& seat) {
    const std::filesystem::path p(out_path);
    const std::filesystem::path fname_path = p.filename();
    const std::string filename = fname_path.string();
    if (filename.empty() || filename == "." || filename == "..") {
        return Status::fail(ErrorCode::invalid_argument,
                            "refusing standalone rekey: invalid output filename '" + out_path + "'", seat);
    }
    const std::filesystem::path parent_path = p.parent_path().empty() ? std::filesystem::path(".") : p.parent_path();

#if defined(_WIN32)
    if (std::filesystem::exists(parent_path / "registry.nvmeta") ||
        std::filesystem::exists(parent_path.parent_path() / "registry.nvmeta")) {
        return Status::fail(ErrorCode::invalid_argument,
                            "refusing standalone rekey inside vault store directory; use VaultStore::rekey_seat",
                            seat, {}, {}, "rotate live seats via VaultStore::rekey_seat");
    }
    const std::wstring wpath = p.wstring();
    HANDLE h = ::CreateFileW(wpath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                             FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD err = ::GetLastError();
        if (err == ERROR_FILE_EXISTS || err == ERROR_ALREADY_EXISTS) {
            return Status::fail(ErrorCode::io_error,
                                "refusing standalone rekey: output file already exists '" + out_path + "'",
                                seat, {}, {}, "choose a new non-existing --out path");
        }
        return Status::fail(ErrorCode::io_error,
                            "failed to create rekey output '" + out_path + "' (win32=" + std::to_string(err) + ")",
                            seat);
    }
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    std::size_t off = 0;
    while (off < size) {
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(size - off, 1u << 20));
        DWORD written = 0;
        if (!::WriteFile(h, bytes + off, chunk, &written, nullptr) || written == 0) {
            ::CloseHandle(h);
            ::DeleteFileW(wpath.c_str());
            return Status::fail(ErrorCode::io_error, "failed writing rekey output '" + out_path + "'", seat);
        }
        off += written;
    }
    if (!::FlushFileBuffers(h)) {
        ::CloseHandle(h);
        return Status::fail(ErrorCode::io_error, "failed flushing rekey output '" + out_path + "'", seat);
    }
    if (!::CloseHandle(h)) {
        return Status::fail(ErrorCode::io_error, "failed closing rekey output '" + out_path + "'", seat);
    }
    return Status::success();
#else
    const int dir_fd = ::open(parent_path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dir_fd < 0) {
        const int e = errno;
        if (e == ELOOP || e == ENOTDIR) {
            return Status::fail(ErrorCode::invalid_argument,
                                "refusing standalone rekey: output parent directory is a symlink or not a directory '" +
                                    parent_path.string() + "'",
                                seat, {}, {}, "write to a real non-symlinked directory");
        }
        return Status::fail(ErrorCode::io_error,
                            "refusing standalone rekey: cannot open output parent directory '" +
                                parent_path.string() + "' (errno=" + std::to_string(e) + ")",
                            seat);
    }
    struct stat dir_st {};
    if (::fstat(dir_fd, &dir_st) != 0 || !S_ISDIR(dir_st.st_mode)) {
        ::close(dir_fd);
        return Status::fail(ErrorCode::io_error,
                            "refusing standalone rekey: output parent is not a directory", seat);
    }
    if (::faccessat(dir_fd, "registry.nvmeta", F_OK, AT_SYMLINK_NOFOLLOW) == 0 ||
        ::faccessat(dir_fd, "../registry.nvmeta", F_OK, AT_SYMLINK_NOFOLLOW) == 0) {
        ::close(dir_fd);
        return Status::fail(ErrorCode::invalid_argument,
                            "refusing standalone rekey inside vault store directory; use VaultStore::rekey_seat",
                            seat, {}, {}, "rotate live seats via VaultStore::rekey_seat");
    }

    const int out_fd = ::openat(dir_fd, filename.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (out_fd < 0) {
        const int e = errno;
        ::close(dir_fd);
        if (e == EEXIST) {
            return Status::fail(ErrorCode::io_error,
                                "refusing standalone rekey: output file already exists '" + out_path + "'",
                                seat, {}, {}, "choose a new non-existing --out path");
        }
        if (e == ELOOP) {
            return Status::fail(ErrorCode::invalid_argument,
                                "refusing standalone rekey: output path is a symlink '" + out_path + "'", seat);
        }
        return Status::fail(ErrorCode::io_error,
                            "failed to create rekey output '" + out_path + "' (errno=" + std::to_string(e) + ")",
                            seat);
    }

    const auto* bytes = static_cast<const std::uint8_t*>(data);
    std::size_t off = 0;
    while (off < size) {
        const ssize_t n = ::write(out_fd, bytes + off, size - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            const int e = errno;
            ::close(out_fd);
            ::unlinkat(dir_fd, filename.c_str(), 0);
            ::close(dir_fd);
            return Status::fail(ErrorCode::io_error,
                                "failed writing rekey output '" + out_path + "' (errno=" + std::to_string(e) + ")",
                                seat);
        }
        off += static_cast<std::size_t>(n);
    }
    if (::fsync(out_fd) != 0) {
        const int e = errno;
        ::close(out_fd);
        ::close(dir_fd);
        return Status::fail(ErrorCode::io_error,
                            "failed fsyncing rekey output '" + out_path + "' (errno=" + std::to_string(e) + ")",
                            seat);
    }
    if (::close(out_fd) != 0) {
        const int e = errno;
        ::close(dir_fd);
        return Status::fail(ErrorCode::io_error,
                            "failed closing rekey output '" + out_path + "' (errno=" + std::to_string(e) + ")",
                            seat);
    }
    if (::fsync(dir_fd) != 0) {
        const int e = errno;
        ::close(dir_fd);
        return Status::fail(ErrorCode::io_error,
                            "failed fsyncing rekey output directory (errno=" + std::to_string(e) + ")", seat);
    }
    ::close(dir_fd);
    return Status::success();
#endif
}

int cmd_rekey(const std::vector<std::string>& args, CliIo& io) {
    std::string seat;
    std::string key_path;
    std::string in_path;
    std::string out_path;
    std::vector<std::string> recipients;

    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i];
        if (a == "--seat" || a == "--as") {
            if (i + 1 >= args.size()) {
                *io.err << "nexus-vault rekey: missing value after " << a << "\n";
                return 2;
            }
            seat = args[++i];
        } else if (a == "--key" || a == "-k") {
            if (i + 1 >= args.size()) {
                *io.err << "nexus-vault rekey: missing value after " << a << "\n";
                return 2;
            }
            key_path = args[++i];
        } else if (a == "--in" || a == "-i") {
            if (i + 1 >= args.size()) {
                *io.err << "nexus-vault rekey: missing value after " << a << "\n";
                return 2;
            }
            in_path = args[++i];
        } else if (a == "--out" || a == "-o") {
            if (i + 1 >= args.size()) {
                *io.err << "nexus-vault rekey: missing value after " << a << "\n";
                return 2;
            }
            out_path = args[++i];
        } else if (a == "--recipient" || a == "-r" || a == "--age") {
            if (i + 1 >= args.size()) {
                *io.err << "nexus-vault rekey: missing value after " << a << "\n";
                return 2;
            }
            split_recipients(args[++i], recipients);
        } else {
            *io.err << "nexus-vault rekey: unknown option '" << a << "'\n";
            return 2;
        }
    }

    if (seat.empty() || key_path.empty() || in_path.empty() || out_path.empty() || recipients.empty()) {
        *io.err << "nexus-vault rekey: --seat, --key, --in, --out, and --recipient are required\n";
        return 2;
    }
    std::filesystem::path canon_in;
    std::filesystem::path canon_out;
    if (is_live_vault_seat_path(in_path, &canon_in) || is_live_vault_seat_path(out_path, &canon_out)) {
        return fail_status(
            *io.err,
            Status::fail(ErrorCode::invalid_argument,
                         "refusing standalone rekey on live vault seat; use VaultStore::rekey_seat",
                         seat, {}, {}, "rotate live seats via VaultStore::rekey_seat"),
            1);
    }
    if (in_path == out_path || (!canon_in.empty() && canon_in == canon_out)) {
        return fail_status(
            *io.err,
            Status::fail(ErrorCode::invalid_argument,
                         "refusing in-place standalone rekey; write to a new non-existing --out path",
                         seat, {}, {}, "pass a distinct non-existing --out path"),
            1);
    }

    // Acquire real SlotLock on the resolved source sibling .lock so concurrent writers are refused fail-closed.
    fs::SlotLock in_slot_lock;
    const std::filesystem::path in_lock_path = canon_in.parent_path() / (canon_in.stem().string() + ".lock");
    if (const Status ls = fs::SlotLock::acquire(in_lock_path.string(), in_slot_lock); !ls.ok()) {
        return fail_status(
            *io.err,
            Status::fail(ErrorCode::lock_busy,
                         "refusing standalone rekey: source lock busy (" + in_lock_path.string() + ")",
                         seat, {}, {}, "wait for active writer or rotate live seats via VaultStore::rekey_seat"),
            1);
    }

    std::vector<PqPublicKey> new_keys;
    if (const Status vs = validate_pq_recipients(recipients, &new_keys, seat); !vs.ok()) {
        return fail_status(*io.err, vs, 1);
    }

    PqIdentity old_id;
    if (const Status ks = load_pq_keyfile(key_path, old_id); !ks.ok()) {
        return fail_status(*io.err, ks, 1);
    }
    std::vector<std::uint8_t> blob;
    if (const Status rs = read_vault_blob(in_path, blob); !rs.ok()) {
        return fail_status(*io.err, rs, 1);
    }

    VaultPayload payload;
    if (const Status os = open_vault_v2(blob, seat, old_id, payload); !os.ok()) {
        return fail_status(*io.err, os, 1);
    }
    ++payload.generation;

    std::vector<std::uint8_t> rekeyed;
    if (const Status ss = seal_vault_v2(seat, new_keys, payload, rekeyed, 256); !ss.ok()) {
        return fail_status(*io.err, ss, 1);
    }
    if (const Status ws = write_rekey_output_exclusive(out_path, rekeyed.data(), rekeyed.size(), seat); !ws.ok()) {
        return fail_status(*io.err, ws, 1);
    }

    *io.out << "REKEY OK seat=" << seat << " generation=" << payload.generation
            << " recipients=" << new_keys.size() << "\n";
    return 0;
}

int cmd_import_legacy(const std::vector<std::string>& args, CliIo& io, bool is_sops) {
    const char* cmd_name = is_sops ? "import-sops" : "import-age";
    std::string in_path;
    std::string age_key_path;
    std::string seat;
    std::string out_path;
    std::vector<std::string> recipients;

    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i];
        if (a == "--in" || a == "-i") {
            if (i + 1 >= args.size()) {
                *io.err << "nexus-vault " << cmd_name << ": missing value after " << a << "\n";
                return 2;
            }
            in_path = args[++i];
        } else if (a == "--age-key" || a == "--key" || a == "-k") {
            if (i + 1 >= args.size()) {
                *io.err << "nexus-vault " << cmd_name << ": missing value after " << a << "\n";
                return 2;
            }
            age_key_path = args[++i];
        } else if (a == "--seat" || a == "--as") {
            if (i + 1 >= args.size()) {
                *io.err << "nexus-vault " << cmd_name << ": missing value after " << a << "\n";
                return 2;
            }
            seat = args[++i];
        } else if (a == "--recipient" || a == "-r" || a == "--age") {
            if (i + 1 >= args.size()) {
                *io.err << "nexus-vault " << cmd_name << ": missing value after " << a << "\n";
                return 2;
            }
            split_recipients(args[++i], recipients);
        } else if (a == "--out" || a == "-o") {
            if (i + 1 >= args.size()) {
                *io.err << "nexus-vault " << cmd_name << ": missing value after " << a << "\n";
                return 2;
            }
            out_path = args[++i];
        } else {
            *io.err << "nexus-vault " << cmd_name << ": unknown option '" << a << "'\n";
            return 2;
        }
    }

    if (in_path.empty() || age_key_path.empty() || seat.empty() || out_path.empty() || recipients.empty()) {
        *io.err << "nexus-vault " << cmd_name
                << ": --in, --age-key, --seat, --recipient, and --out are required\n";
        return 2;
    }
    if (!is_valid_seat_name(seat)) {
        return fail_status(*io.err, Status::fail(ErrorCode::invalid_argument, "invalid seat name: " + seat), 2);
    }

    std::vector<PqPublicKey> pq_keys;
    if (const Status vs = validate_pq_recipients(recipients, &pq_keys, seat); !vs.ok()) {
        return fail_status(*io.err, vs, 1);
    }

    SecretBytes age_key_raw;
    if (const Status ks = fs::secure_read_file(age_key_path, kMaxKeyFileBytes, age_key_raw, true); !ks.ok()) {
        return fail_status(*io.err, ks, 1);
    }
    SecretBytes doc_raw;
    if (const Status ds = fs::secure_read_file(in_path, kMaxVaultFileBytes, doc_raw, false); !ds.ok()) {
        return fail_status(*io.err, ds, 1);
    }

    VaultPayload payload;
    payload.generation = 1;
    if (is_sops) {
        if (const Status is = compat::import_sops_classic(doc_raw.view_utf8(), age_key_raw.view_utf8(), payload.secrets);
            !is.ok()) {
            return fail_status(*io.err, is, 1);
        }
    } else {
        SecretBytes plaintext;
        if (const Status as = compat::decrypt_age_v1_classic(doc_raw.view_utf8(), age_key_raw.view_utf8(), plaintext);
            !as.ok()) {
            return fail_status(*io.err, as, 1);
        }
        if (contains_pem_marker(plaintext.view_utf8())) {
            return fail_status(
                *io.err,
                Status::fail(ErrorCode::invalid_argument,
                             "multi-line PEM values are not supported in legacy KV bundles", seat, {}, {},
                             "use --name NAME --value-file PATH or --name NAME (stdin)"),
                1);
        }
        if (const Status ps = compat::parse_legacy_kv_bundle(plaintext.view_utf8(), payload.secrets); !ps.ok()) {
            return fail_status(*io.err, ps, 1);
        }
    }
    if (const Status ns = validate_secret_names(payload.secrets); !ns.ok()) {
        return fail_status(*io.err, ns, 1);
    }

    std::vector<std::uint8_t> blob;
    if (const Status ss = seal_vault_v2(seat, pq_keys, payload, blob, 256); !ss.ok()) {
        return fail_status(*io.err, ss, 1);
    }
    if (const Status ws = fs::durable_replace(out_path, blob.data(), blob.size()); !ws.ok()) {
        return fail_status(*io.err, ws, 1);
    }

    *io.out << "IMPORT OK seat=" << seat << " entries=" << payload.secrets.size()
            << " recipients=" << pq_keys.size() << "\n";
    return 0;
}

} // namespace

int run_vault_cli(const std::vector<std::string>& args, CliIo& io, const CliOptions& opts) {
    std::istringstream empty_in;
    std::ostringstream sink_out;
    std::ostringstream sink_err;
    CliIo eff = io;
    if (!eff.in) eff.in = &empty_in;
    if (!eff.out) eff.out = &sink_out;
    if (!eff.err) eff.err = &sink_err;

    if (args.empty()) {
        write_usage(*eff.err);
        return 2;
    }

    const std::string& cmd = args[0];
    if (cmd == "help" || cmd == "--help" || cmd == "-h") {
        write_usage(*eff.out);
        return 0;
    }
    if (cmd == "keygen") {
        return cmd_keygen(args, eff, opts);
    }
    if (cmd == "seal" || cmd == "encrypt") {
        return cmd_seal(args, eff);
    }
    if (cmd == "unseal" || cmd == "decrypt") {
        return cmd_unseal(args, eff);
    }
    if (cmd == "inspect") {
        return cmd_inspect(args, eff);
    }
    if (cmd == "rekey") {
        return cmd_rekey(args, eff);
    }
    if (cmd == "import-sops") {
        return cmd_import_legacy(args, eff, true);
    }
    if (cmd == "import-age") {
        return cmd_import_legacy(args, eff, false);
    }

    *eff.err << "nexus-vault: unknown command '" << cmd << "'\n";
    write_usage(*eff.err);
    return 2;
}

int run_vault_cli(int argc, char** argv) {
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) {
        args.emplace_back(argv[i]);
    }
    CliIo io{&std::cin, &std::cout, &std::cerr};
    return run_vault_cli(args, io);
}

} // namespace nexus::app::vault
