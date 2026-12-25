// nexus's own copy of Codex: the fetch, its checks and its placing (vendor_fetch.h). Ported from v1's
// drivers/rpc/nexus_rpc/harness_fetch.py (codex, fetch_harness), with its English moved to
// scripts/policy/vendor_updates.star (each refusal here is a Note).

#include "vendor_fetch.h"

#include "inflate.h"
#include "json.h"
#include "pq_sign.h"

#include <cctype>
#include <cerrno>
#include <cstring>
#include <random>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::drivers::vendor_update {

namespace {

Note note(std::string kind, std::map<std::string, std::string> fields = {}) {
    Note n;
    n.kind = std::move(kind);
    n.fields = std::move(fields);
    return n;
}

bool starts_with(std::string_view s, std::string_view p) { return s.substr(0, p.size()) == p; }

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string hex_sha256(std::string_view data) {
    return lower(sha256_hex(ByteSpan(reinterpret_cast<const std::uint8_t*>(data.data()), data.size())));
}

bool is_hex64(std::string_view s) {
    if (s.size() != 64) return false;
    for (const char c : s) {
        if (!std::isxdigit(static_cast<unsigned char>(c))) return false;
    }
    return true;
}

// The body at an HTTPS address, through the port, held to its limit here as well.
bool fetched(const Get& get, const std::string& url, std::size_t limit, std::string* body, Note* why) {
    if (!starts_with(url, "https://")) {
        *why = note("fetch-not-https", {{"url", url}});
        return false;
    }
    if (!get) {
        *why = note("fetch-no-network");
        return false;
    }
    body->clear();
    if (!get(url, limit, body, why)) return false;
    if (body->size() > limit) {
        body->clear();
        *why = note("fetch-too-large", {{"url", url}, {"limit", std::to_string(limit)}});
        return false;
    }
    return true;
}

// An absolute path with no empty, `.` or `..` part.
bool clean_path(const std::string& p) {
    if (p.size() < 2 || p[0] != '/' || p.back() == '/') return false;
    std::size_t at = 1;
    while (at <= p.size()) {
        const std::size_t slash = p.find('/', at);
        const std::string part = p.substr(at, slash == std::string::npos ? std::string::npos : slash - at);
        if (part.empty() || part == "." || part == "..") return false;
        if (slash == std::string::npos) break;
        at = slash + 1;
    }
    return true;
}

#ifndef _WIN32
std::string sys_error(int e) { return std::strerror(e); }

// mkdir -p: each part made as needed, the last with mode 0700 (v1: Path.mkdir(mode=0o700, parents=True)).
bool make_dirs(const std::string& dir, std::string* detail) {
    for (std::size_t at = 1; at <= dir.size(); ++at) {
        if (at != dir.size() && dir[at] != '/') continue;
        const std::string part = dir.substr(0, at);
        const mode_t mode = at == dir.size() ? 0700 : 0777;
        struct stat st {};
        if (::stat(part.c_str(), &st) == 0) {
            if (!S_ISDIR(st.st_mode)) {
                *detail = part + ": " + sys_error(ENOTDIR);
                return false;
            }
            continue;
        }
        if (::mkdir(part.c_str(), mode) != 0 && errno != EEXIST) {
            *detail = part + ": " + sys_error(errno);
            return false;
        }
    }
    struct stat st {};
    if (::stat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
        *detail = dir + ": not a directory";
        return false;
    }
    return true;
}

// The SHA-256 of the regular file at `path` (never through a link); nothing when there is none.
std::optional<std::string> file_sha256(const std::string& path) {
    struct stat st {};
    if (::lstat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return std::nullopt;
    const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return std::nullopt;
    std::string data;
    char buf[1 << 16];
    bool ok = true;
    while (true) {
        const ssize_t n = ::read(fd, buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) {
            ok = false;
            break;
        }
        if (n == 0) break;
        data.append(buf, static_cast<std::size_t>(n));
        if (data.size() > kFetchLimit) {
            ok = false;
            break;
        }
    }
    ::close(fd);
    if (!ok) return std::nullopt;
    return hex_sha256(data);
}

std::string temp_name() {
    std::random_device rd;
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out = ".fetch-";
    for (int i = 0; i < 4; ++i) {
        const unsigned v = rd();
        for (int k = 0; k < 4; ++k) out.push_back(kHex[(v >> (k * 4)) & 0xfu]);
    }
    return out;
}
#endif

} // namespace

std::optional<Platform> this_platform(Note* why) {
#if defined(__APPLE__)
    const std::string system = "darwin", os = "macos";
#elif defined(__linux__)
    const std::string system = "linux", os = "linux";
#elif defined(_WIN32)
    const std::string system = "win32", os;
#else
    const std::string system = "unknown", os;
#endif
#if defined(__x86_64__) || defined(_M_X64)
    const std::string machine = "x86_64", arch = "x86_64";
#elif defined(__aarch64__) || defined(_M_ARM64)
    const std::string machine = "arm64", arch = "aarch64";
#else
    const std::string machine = "unknown", arch;
#endif
    if (os.empty() || arch.empty()) {
        *why = note("fetch-platform", {{"system", system}, {"machine", machine}});
        return std::nullopt;
    }
    return Platform{os, arch};
}

std::string codex_target(const Platform& p) {
    if (p.os == "linux" && p.arch == "x86_64") return "x86_64-unknown-linux-musl";
    if (p.os == "linux" && p.arch == "aarch64") return "aarch64-unknown-linux-musl";
    if (p.os == "macos" && p.arch == "x86_64") return "x86_64-apple-darwin";
    if (p.os == "macos" && p.arch == "aarch64") return "aarch64-apple-darwin";
    return {};
}

bool fetch_version(std::string_view v) {
    if (v.empty() || v.size() > 64 || v[0] < '0' || v[0] > '9') return false;
    for (const char c : v) {
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '.' && c != '-') return false;
    }
    return true;
}

bool fetch_codex(const Platform& p, const std::string& version, const Get& get, Fetched* out, Note* why) {
    const std::string target = codex_target(p);
    if (target.empty()) {
        *why = note("fetch-no-target", {{"os", p.os}, {"arch", p.arch}});
        return false;
    }
    if (!version.empty() && !fetch_version(version)) {
        *why = note("fetch-not-version", {{"version", version}});
        return false;
    }
    const std::string where = std::string(kCodexReleases) + (version.empty() ? "/latest" : "/tags/rust-v" + version);
    std::string body;
    if (!fetched(get, where, kReleaseLimit, &body, why)) return false;
    JsonValue release;
    if (!parse_json(body, release, kReleaseLimit).is_ok()) {
        *why = note("fetch-not-json", {{"what", where}});
        return false;
    }
    if (!release.is_object()) {
        *why = note("fetch-not-object", {{"what", where}});
        return false;
    }
    const std::optional<std::string> tag = release.get_str("tag_name");
    if (!tag || !starts_with(*tag, "rust-v")) {
        *why = note("fetch-no-release", {{"where", where}});
        return false;
    }
    const std::string found = tag->substr(6);
    if (!version.empty() && found != version) {
        *why = note("fetch-wrong-release", {{"where", where}, {"found", found}, {"version", version}});
        return false;
    }
    if (!fetch_version(found)) {
        *why = note("fetch-vendor-not-version", {{"version", found}});
        return false;
    }
    const std::string name = "codex-" + target + ".tar.gz";
    const JsonValue* asset = nullptr;
    std::size_t named = 0;
    if (const JsonValue* assets = release.get("assets"); assets != nullptr && assets->is_array()) {
        for (const JsonValue& a : *assets->as_array()) {
            if (!a.is_object() || a.get_str("name") != name) continue;
            ++named;
            asset = &a;
        }
    }
    if (named != 1) {
        *why = note("fetch-no-asset", {{"version", found}, {"name", name}, {"count", std::to_string(named)}});
        return false;
    }
    const std::optional<std::string> url = asset->get_str("browser_download_url");
    const std::optional<std::string> digest = asset->get_str("digest");
    if (!url || !starts_with(*url, kCodexDownloads)) {
        *why = note("fetch-asset-elsewhere", {{"version", found}, {"name", name}, {"prefix", std::string(kCodexDownloads)}});
        return false;
    }
    if (!digest || !starts_with(*digest, "sha256:") || !is_hex64(std::string_view(*digest).substr(7))) {
        *why = note("fetch-no-digest", {{"version", found}, {"name", name}});
        return false;
    }
    const std::string expected = digest->substr(7);
    std::string archive;
    if (!fetched(get, *url, kFetchLimit, &archive, why)) return false;
    const std::string got = hex_sha256(archive);
    if (got != lower(expected)) {
        *why = note("fetch-digest", {{"url", *url}, {"got", got}, {"expected", expected}});
        return false;
    }
    std::string tar;
    if (const inflate::Fault f = inflate::gunzip(archive, kFetchLimit, &tar); f != inflate::Fault::None) {
        *why = note("fetch-archive", {{"url", *url}, {"fault", std::string(inflate::fault_name(f))}});
        return false;
    }
    archive.clear();
    archive.shrink_to_fit();
    const std::string member = "codex-" + target;
    inflate::Member m;
    if (const inflate::Fault f = inflate::tar_member(tar, member, &m); f != inflate::Fault::None) {
        *why = note("fetch-archive", {{"url", *url}, {"fault", std::string(inflate::fault_name(f))}});
        return false;
    }
    if (m.found != 1 || !m.regular) {
        *why = note("fetch-no-program", {{"url", *url}, {"name", member}});
        return false;
    }
    out->version = found;
    out->sha256 = hex_sha256(m.data);
    out->program = std::move(m.data);
    return true;
}

bool place(const std::string& dir, const std::string& name, const std::string& program, const std::string& sha256,
           std::string* path, Note* why) {
    const std::string target = dir + "/" + name;
#ifdef _WIN32
    (void)program;
    (void)sha256;
    (void)path;
    *why = note("fetch-place", {{"path", target}, {"detail", "nexus fetches no vendor build on Windows"}});
    return false;
#else
    std::string detail;
    if (!clean_path(dir) || name.empty() || name.find('/') != std::string::npos || name == "." || name == "..") {
        *why = note("fetch-directory", {{"directory", target}});
        return false;
    }
    if (!make_dirs(dir, &detail)) {
        *why = note("fetch-place", {{"path", target}, {"detail", detail}});
        return false;
    }
    if (const std::optional<std::string> have = file_sha256(target); have && *have == lower(sha256)) {
        *path = target;   // the same program is there already: kept as it is
        return true;
    }
    const std::string temp = dir + "/" + temp_name();
    const int fd = ::open(temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0700);
    if (fd < 0) {
        *why = note("fetch-place", {{"path", target}, {"detail", temp + ": " + sys_error(errno)}});
        return false;
    }
    bool ok = true;
    std::size_t at = 0;
    while (ok && at < program.size()) {
        const ssize_t n = ::write(fd, program.data() + at, program.size() - at);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            ok = false;
            detail = temp + ": " + sys_error(errno);
            break;
        }
        at += static_cast<std::size_t>(n);
    }
    if (ok && ::fsync(fd) != 0) {
        ok = false;
        detail = temp + ": " + sys_error(errno);
    }
    if (::close(fd) != 0 && ok) {
        ok = false;
        detail = temp + ": " + sys_error(errno);
    }
    if (ok && ::rename(temp.c_str(), target.c_str()) != 0) {
        ok = false;
        detail = target + ": " + sys_error(errno);
    }
    if (!ok) {
        ::unlink(temp.c_str());
        *why = note("fetch-place", {{"path", target}, {"detail", detail}});
        return false;
    }
    // The rename made durable as well (v1 does not; stronger, and a failure here loses nothing already placed).
    if (const int d = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC); d >= 0) {
        (void)::fsync(d);
        ::close(d);
    }
    *path = target;
    return true;
#endif
}

bool fetch_and_place(const std::string& binaries, const Platform& p, const std::string& version, const Get& get,
                     std::string* placed, std::string* found, Note* why) {
    if (!clean_path(binaries)) {
        *why = note("fetch-directory", {{"directory", binaries}});
        return false;
    }
    Fetched f;
    if (!fetch_codex(p, version, get, &f, why)) return false;
    if (!place(binaries + "/codex-" + f.version + "-" + p.os + "-" + p.arch, "codex", f.program, f.sha256, placed,
               why))
        return false;
    if (found != nullptr) *found = f.version;
    return true;
}

std::function<bool(const std::string& harness, const std::string& version, std::string* placed, Note* why)>
fetch_port(std::string binaries, Get get) {
    return [binaries = std::move(binaries), get = std::move(get)](const std::string& harness, const std::string& version,
                                                                   std::string* placed, Note* why) {
        if (harness != "codex") {
            *why = note("fetch-not-codex", {{"harness", harness}});
            return false;
        }
        const std::optional<Platform> p = this_platform(why);
        if (!p) return false;
        return fetch_and_place(binaries, *p, version, get, placed, nullptr, why);
    };
}

} // namespace nexus::app::drivers::vendor_update
