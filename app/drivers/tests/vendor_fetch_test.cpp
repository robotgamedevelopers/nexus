// Unit tests of nexus's own fetch of Codex (app/drivers/vendor_fetch.h), ported from v1's
// drivers/rpc/test_harness_fetch.py cases for codex (rowan/harness-update-busy-fleet): the release checks (its tag, one
// asset, the download address, the digest's form and its match), the program read from the archive (one regular
// member), the bounds, the platform's target, the version's form, and the placing (a copy kept when equal, a new one
// written whole and renamed over). The network is a fake Get (no socket, no real time); the placing writes only in a
// directory this test makes in its own working directory, and removes it.
//
//   app_drivers_vendor_fetch_test           runs every group
//   app_drivers_vendor_fetch_test <group>   runs one: release archive place port

#include "inflate.h"
#include "inflate_vectors.h"
#include "pq_sign.h"
#include "vendor_fetch.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

using namespace nexus::app::drivers::vendor_update;
namespace inflate = nexus::app::drivers::inflate;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

std::string sha(const std::string& s) {
    return nexus::app::drivers::sha256_hex(
        nexus::app::drivers::ByteSpan(reinterpret_cast<const std::uint8_t*>(s.data()), s.size()));
}

const Platform kLinux{"linux", "x86_64"};
const std::string kTarget = "x86_64-unknown-linux-musl";
const std::string kAsset = "codex-" + kTarget + ".tar.gz";
const std::string kProgram = "#!/bin/sh\necho codex-cli 0.154.0\n";
const std::string kTag = std::string(kCodexReleases) + "/tags/rust-v0.154.0";
const std::string kLatest = std::string(kCodexReleases) + "/latest";
const std::string kUrl = std::string(kCodexDownloads) + "rust-v0.154.0/" + kAsset;

// ---- archives, built as tar and gzip write them ----

std::string octal(std::uint64_t v, std::size_t width) {
    std::string s(width - 1, '0');
    for (std::size_t i = width - 1; i-- > 0;) {
        s[i] = static_cast<char>('0' + (v & 7u));
        v >>= 3;
    }
    return s + '\0';
}

std::string entry(const std::string& name, char type, const std::string& data, const std::string& link = {}) {
    std::string h(512, '\0');
    h.replace(0, name.size(), name);
    h.replace(100, 8, octal(0755, 8));
    h.replace(108, 8, octal(0, 8));
    h.replace(116, 8, octal(0, 8));
    h.replace(124, 12, octal(data.size(), 12));
    h.replace(136, 12, octal(0, 12));
    h[156] = type;
    h.replace(157, link.size(), link);
    h.replace(257, 6, std::string("ustar\0", 6));
    h.replace(263, 2, "00");
    h.replace(148, 8, std::string(8, ' '));
    unsigned sum = 0;
    for (const char c : h) sum += static_cast<unsigned char>(c);
    h.replace(148, 8, octal(sum, 7) + ' ');
    std::string padded = data;
    padded.resize((data.size() + 511) / 512 * 512, '\0');
    return h + padded;
}

std::string le(std::uint32_t v, int n) {
    std::string s;
    for (int i = 0; i < n; ++i) s.push_back(static_cast<char>((v >> (8 * i)) & 0xffu));
    return s;
}

// gzip of `data` in stored blocks (RFC 1951 3.2.4).
std::string gz(const std::string& data) {
    std::string out("\x1f\x8b\x08\x00\x00\x00\x00\x00\x00\xff", 10);
    std::size_t at = 0;
    do {
        const std::size_t len = std::min<std::size_t>(65535, data.size() - at);
        const bool last = at + len == data.size();
        out.push_back(last ? '\x01' : '\x00');
        out += le(static_cast<std::uint32_t>(len), 2) + le(static_cast<std::uint32_t>(~len & 0xffffu), 2);
        out.append(data, at, len);
        at += len;
    } while (at < data.size());
    return out + le(inflate::crc32(data), 4) + le(static_cast<std::uint32_t>(data.size()), 4);
}

const std::string kEnd(1024, '\0');
std::string tarGz(const std::string& tar) { return gz(tar + kEnd); }
const std::string kArchive = tarGz(entry("README", '0', "not it\n") + entry("codex-" + kTarget, '0', kProgram));

// ---- the release, as GitHub's API answers ----

std::string asset(const std::string& name, const std::string& url, const std::string& digest) {
    std::string a = "{\"name\": \"" + name + "\", \"browser_download_url\": \"" + url + "\"";
    if (!digest.empty()) a += ", \"digest\": \"" + digest + "\"";
    return a + ", \"size\": 3}";
}

std::string release(const std::string& tag, const std::vector<std::string>& assets) {
    std::string s = "{\"tag_name\": \"" + tag + "\", \"name\": \"x\", \"assets\": [";
    for (std::size_t i = 0; i < assets.size(); ++i) s += (i ? ", " : "") + assets[i];
    return s + "]}";
}

// The network: each address's body; every call recorded, with its limit.
struct Net {
    std::map<std::string, std::string> bodies;
    std::vector<std::pair<std::string, std::size_t>> calls;
    bool ignoreLimit = false;   // a port that hands back more than it was asked to (held to the limit by the fetch)
    Get get() {
        return [this](const std::string& url, std::size_t limit, std::string* body, Note* why) {
            calls.emplace_back(url, limit);
            const auto at = bodies.find(url);
            if (at == bodies.end()) {
                *why = Note{"command", {{"command", "/usr/bin/curl -fsSL " + url}, {"end", "exited"}, {"code", "22"}}};
                return false;
            }
            if (at->second.size() > limit && !ignoreLimit) {
                *why = Note{"fetch-too-large", {{"url", url}, {"limit", std::to_string(limit)}}};
                return false;
            }
            *body = at->second;
            return true;
        };
    }
};

// A release of 0.154.0 for this asset, as it should be; the test changes one thing.
Net good(const std::string& archive = kArchive) {
    Net n;
    n.bodies[kTag] = release("rust-v0.154.0", {asset("codex-aarch64-apple-darwin.tar.gz", kUrl + "x", "sha256:" + std::string(64, 'a')),
                                                asset(kAsset, kUrl, "sha256:" + sha(archive))});
    n.bodies[kLatest] = n.bodies[kTag];
    n.bodies[kUrl] = archive;
    return n;
}

std::string refusal(Net& n, const std::string& version = "0.154.0", const Platform& p = kLinux) {
    Fetched f;
    Note why;
    const bool ok = fetch_codex(p, version, n.get(), &f, &why);
    if (ok) return "fetched";
    return why.kind;
}

void testRelease() {
    // The targets, as v1's CODEX_TARGETS; the version's form, as v1's VERSION.
    CHECK(codex_target({"linux", "x86_64"}) == "x86_64-unknown-linux-musl");
    CHECK(codex_target({"linux", "aarch64"}) == "aarch64-unknown-linux-musl");
    CHECK(codex_target({"macos", "x86_64"}) == "x86_64-apple-darwin");
    CHECK(codex_target({"macos", "aarch64"}) == "aarch64-apple-darwin");
    CHECK(codex_target({"windows", "x86_64"}).empty() && codex_target({"linux", "riscv64"}).empty());
    Note why;
    const auto here = this_platform(&why);
    CHECK(here && !codex_target(*here).empty());   // the benches and CI are Linux or macOS on x86-64 or arm64
    for (const char* v : {"0.154.0", "1", "0.154.0-alpha.1", "9abc"}) CHECK(fetch_version(v));
    for (const char* v : {"", "v0.154.0", ".1", "0.154.0/..", "0 1", "-1", "0.154.0+b"}) CHECK(!fetch_version(v));
    CHECK(fetch_version(std::string(64, '1')) && !fetch_version(std::string(65, '1')));

    // The release as it should be: the program, its version, its SHA-256; the release JSON asked with its limit, the
    // archive with its own.
    {
        Net n = good();
        Fetched f;
        CHECK(fetch_codex(kLinux, "0.154.0", n.get(), &f, &why));
        CHECK(f.version == "0.154.0" && f.program == kProgram && f.sha256 == sha(kProgram));
        CHECK(n.calls.size() == 2 && n.calls[0] == std::make_pair(kTag, kReleaseLimit) &&
              n.calls[1] == std::make_pair(kUrl, kFetchLimit));
        // The newest, without a version: the latest release, its version its own.
        Net l = good();
        CHECK(fetch_codex(kLinux, "", l.get(), &f, &why) && f.version == "0.154.0" && l.calls[0].first == kLatest);
        // The digest's hex in capitals is the same digest (v1 compares in lower case).
        Net c = good();
        std::string upper = sha(kArchive);
        for (char& ch : upper) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        c.bodies[kTag] = release("rust-v0.154.0", {asset(kAsset, kUrl, "sha256:" + upper)});
        CHECK(refusal(c) == "fetched");
    }
    // Every refusal, nothing fetched past it.
    {
        Net n = good();
        CHECK(refusal(n, "0.154.0", Platform{"freebsd", "x86_64"}) == "fetch-no-target" && n.calls.empty());
        CHECK(refusal(n, "../0.154.0") == "fetch-not-version" && n.calls.empty());
    }
    {
        Net n = good();   // a release whose tag is another version
        n.bodies[kTag] = release("rust-v0.155.0", {asset(kAsset, kUrl, "sha256:" + sha(kArchive))});
        Fetched f;
        CHECK(!fetch_codex(kLinux, "0.154.0", n.get(), &f, &why) && why.kind == "fetch-wrong-release" &&
              why.get("found") == "0.155.0" && n.calls.size() == 1);
        n.bodies[kTag] = release("v0.154.0", {asset(kAsset, kUrl, "sha256:" + sha(kArchive))});
        CHECK(refusal(n) == "fetch-no-release");
        n.bodies[kTag] = "{\"assets\": []}";
        CHECK(refusal(n) == "fetch-no-release");
        n.bodies[kTag] = "{\"tag_name\": 154}";
        CHECK(refusal(n) == "fetch-no-release");
        n.bodies[kLatest] = release("rust-v0.154.0/../x", {});
        CHECK(refusal(n, "") == "fetch-vendor-not-version");
    }
    {
        Net n = good();   // no asset for this target; two of it
        n.bodies[kTag] = release("rust-v0.154.0", {asset("codex-aarch64-apple-darwin.tar.gz", kUrl, "sha256:" + sha(kArchive))});
        Fetched f;
        CHECK(!fetch_codex(kLinux, "0.154.0", n.get(), &f, &why) && why.kind == "fetch-no-asset" && why.get("count") == "0");
        n.bodies[kTag] = release("rust-v0.154.0", {asset(kAsset, kUrl, "sha256:" + sha(kArchive)),
                                                    asset(kAsset, kUrl, "sha256:" + sha(kArchive))});
        CHECK(!fetch_codex(kLinux, "0.154.0", n.get(), &f, &why) && why.kind == "fetch-no-asset" && why.get("count") == "2");
        n.bodies[kTag] = "{\"tag_name\": \"rust-v0.154.0\"}";
        CHECK(refusal(n) == "fetch-no-asset");
        n.bodies[kTag] = "{\"tag_name\": \"rust-v0.154.0\", \"assets\": {\"name\": \"" + kAsset + "\"}}";
        CHECK(refusal(n) == "fetch-no-asset");
        CHECK(n.calls.size() == 4);   // the archive never asked for
    }
    {
        Net n = good();   // the download address elsewhere
        for (const std::string& url : {std::string("https://example.com/") + kAsset,
                                       std::string("http://github.com/openai/codex/releases/download/") + kAsset,
                                       std::string("https://github.com/openai/codex/releases/downloads/") + kAsset,
                                       std::string("https://github.com/openai/codexx/releases/download/") + kAsset}) {
            n.bodies[kTag] = release("rust-v0.154.0", {asset(kAsset, url, "sha256:" + sha(kArchive))});
            CHECK(refusal(n) == "fetch-asset-elsewhere");
        }
        n.bodies[kTag] = "{\"tag_name\": \"rust-v0.154.0\", \"assets\": [{\"name\": \"" + kAsset + "\"}]}";
        CHECK(refusal(n) == "fetch-asset-elsewhere");
        for (const auto& [url, limit] : n.calls) CHECK(url == kTag && limit == kReleaseLimit);
    }
    {
        Net n = good();   // the digest's form
        for (const std::string& digest : {std::string(""), "sha512:" + sha(kArchive), sha(kArchive),
                                          "sha256:" + sha(kArchive).substr(1), "sha256:" + sha(kArchive) + "0",
                                          "sha256:" + std::string(63, 'a') + "g", "SHA256:" + sha(kArchive)}) {
            n.bodies[kTag] = release("rust-v0.154.0", {asset(kAsset, kUrl, digest)});
            CHECK(refusal(n) == "fetch-no-digest");
        }
        for (const auto& [url, limit] : n.calls) CHECK(url == kTag);
    }
    {
        Net n = good();   // the archive is not the one the digest names
        n.bodies[kUrl] = tarGz(entry("codex-" + kTarget, '0', "something else"));
        Fetched f;
        CHECK(!fetch_codex(kLinux, "0.154.0", n.get(), &f, &why) && why.kind == "fetch-digest" &&
              why.get("got") == sha(n.bodies[kUrl]) && why.get("expected") == sha(kArchive) && f.program.empty());
    }
    {
        Net n = good();   // not JSON; not an object
        n.bodies[kTag] = "{\"tag_name\": ";
        CHECK(refusal(n) == "fetch-not-json");
        n.bodies[kTag] = "[1, 2]";
        CHECK(refusal(n) == "fetch-not-object");
    }
    {
        // Oversize: the port refuses past its limit; one that hands back more anyway is held to it here.
        Net n = good();
        n.bodies[kTag] = std::string(kReleaseLimit + 1, ' ');
        CHECK(refusal(n) == "fetch-too-large");
        n.ignoreLimit = true;
        Fetched f;
        CHECK(!fetch_codex(kLinux, "0.154.0", n.get(), &f, &why) && why.kind == "fetch-too-large" &&
              why.get("limit") == std::to_string(kReleaseLimit));
        // The port's own failure is passed on as it is.
        Net down;
        CHECK(!fetch_codex(kLinux, "0.154.0", down.get(), &f, &why) && why.kind == "command");
        // No port at all.
        CHECK(!fetch_codex(kLinux, "0.154.0", Get{}, &f, &why) && why.kind == "fetch-no-network");
    }
}

void testArchive() {
    Note why;
    Fetched f;
    // No program; the program a link, a directory, a hard link; two of it: not kept.
    for (const std::string& tar : {entry("README", '0', "x"), entry("codex-" + kTarget, '2', "", "/bin/sh"),
                                   entry("codex-" + kTarget, '1', "", "README"), entry("codex-" + kTarget + "/", '5', ""),
                                   entry("codex-" + kTarget, '0', "a") + entry("./codex-" + kTarget, '0', "b"),
                                   entry("bin/codex-" + kTarget, '0', kProgram), entry("../codex-" + kTarget, '0', kProgram),
                                   entry("codex-" + kTarget + "x", '0', "a")}) {
        Net n = good(tarGz(tar));
        CHECK(!fetch_codex(kLinux, "0.154.0", n.get(), &f, &why) && why.kind == "fetch-no-program" &&
              why.get("name") == "codex-" + kTarget);
    }
    // ./codex-<target> is the program, as v1.
    {
        Net n = good(tarGz(entry("./codex-" + kTarget, '0', kProgram)));
        CHECK(fetch_codex(kLinux, "0.154.0", n.get(), &f, &why) && f.program == kProgram);
    }
    // Python's own tarfile archive (a pax header before the program), on the platform it was made for.
    {
        Net n = good(kTarGz);
        CHECK(fetch_codex(kLinux, "0.154.0", n.get(), &f, &why) && f.program == kProgram);
    }
    // Not a gzip; a gzip whose CRC is wrong; a tar whose header is bad: said by the archive's fault.
    {
        std::string badCrc = kArchive;
        badCrc[badCrc.size() - 8] = static_cast<char>(badCrc[badCrc.size() - 8] ^ 1);
        std::string badTar = entry("codex-" + kTarget, '0', kProgram);
        badTar[0] = 'C';
        const std::vector<std::pair<std::string, std::string>> cases = {
            {"PK\x03\x04 not a gzip", "header"}, {badCrc, "crc"}, {tarGz(badTar), "tar"},
            {kArchive.substr(0, kArchive.size() - 3), "truncated"}};
        for (const auto& [archive, fault] : cases) {
            Net n = good(archive);
            CHECK(!fetch_codex(kLinux, "0.154.0", n.get(), &f, &why) && why.kind == "fetch-archive" &&
                  why.get("fault") == fault);
        }
    }
}

// A directory of the test's own, in its working directory; removed at the end.
struct Scratch {
    std::string dir;
    Scratch() {
        char cwd[4096];
        if (::getcwd(cwd, sizeof cwd) == nullptr) std::abort();
        std::string pattern = std::string(cwd) + "/vendor_fetch_test.XXXXXX";
        if (::mkdtemp(pattern.data()) == nullptr) std::abort();
        dir = pattern;
    }
    ~Scratch() { remove(dir); }
    static void remove(const std::string& path) {
        struct stat st {};
        if (::lstat(path.c_str(), &st) != 0) return;
        if (S_ISDIR(st.st_mode)) {
            if (DIR* d = ::opendir(path.c_str())) {
                while (const dirent* e = ::readdir(d)) {
                    const std::string name = e->d_name;
                    if (name != "." && name != "..") remove(path + "/" + name);
                }
                ::closedir(d);
            }
            ::rmdir(path.c_str());
        } else {
            ::unlink(path.c_str());
        }
    }
};

std::string read(const std::string& path) {
    std::string out;
    if (FILE* f = std::fopen(path.c_str(), "rb")) {
        char buf[4096];
        std::size_t n = 0;
        while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
        std::fclose(f);
    }
    return out;
}

std::vector<std::string> names(const std::string& dir) {
    std::vector<std::string> out;
    if (DIR* d = ::opendir(dir.c_str())) {
        while (const dirent* e = ::readdir(d)) {
            const std::string name = e->d_name;
            if (name != "." && name != "..") out.push_back(name);
        }
        ::closedir(d);
    }
    return out;
}

void testPlace() {
    Scratch s;
    const std::string binaries = s.dir + "/server/harness-binaries";   // made as needed
    const std::string home = binaries + "/codex-0.154.0-linux-x86_64";
    Note why;
    std::string placed, found;
    // Fetched and placed at v1's name, mode 0700, written whole; no temporary file is left.
    {
        Net n = good();
        CHECK(fetch_and_place(binaries, kLinux, "0.154.0", n.get(), &placed, &found, &why));
        CHECK(placed == home + "/codex" && found == "0.154.0" && read(placed) == kProgram);
        struct stat st {};
        CHECK(::lstat(placed.c_str(), &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0777) == 0700);
        CHECK(::stat(home.c_str(), &st) == 0 && S_ISDIR(st.st_mode) && (st.st_mode & 0077) == 0);
        CHECK(names(home) == std::vector<std::string>{"codex"});
    }
    // A copy already there with the same SHA-256 is kept as it is (the same file, not written again).
    struct stat first {};
    CHECK(::lstat(placed.c_str(), &first) == 0);
    {
        Net n = good();
        std::string again;
        CHECK(fetch_and_place(binaries, kLinux, "0.154.0", n.get(), &again, nullptr, &why) && again == placed);
        struct stat st {};
        CHECK(::lstat(again.c_str(), &st) == 0 && st.st_ino == first.st_ino);
    }
    // A different file there is replaced, by a rename (a new file: a turn running the old one keeps it).
    {
        CHECK(place(home, "codex", "other bytes", sha("other bytes"), &placed, &why) && read(placed) == "other bytes");
        struct stat st {};
        CHECK(::lstat(placed.c_str(), &st) == 0 && st.st_ino != first.st_ino);
        CHECK(names(home) == std::vector<std::string>{"codex"});
    }
    // A link there is replaced by the file, never followed.
    {
        const std::string target = s.dir + "/elsewhere";
        CHECK(place(s.dir, "elsewhere", "theirs", sha("theirs"), &placed, &why));
        ::unlink((home + "/codex").c_str());
        CHECK(::symlink(target.c_str(), (home + "/codex").c_str()) == 0);
        CHECK(place(home, "codex", "theirs", sha("theirs"), &placed, &why));   // same bytes, but behind a link
        struct stat st {};
        CHECK(::lstat(placed.c_str(), &st) == 0 && S_ISREG(st.st_mode) && read(target) == "theirs");
    }
    // Refused: a directory that is not absolute and clean; one that cannot be made (a file in its way).
    {
        Net n = good();
        CHECK(!fetch_and_place("relative/dir", kLinux, "0.154.0", n.get(), &placed, nullptr, &why) &&
              why.kind == "fetch-directory" && n.calls.empty());
        CHECK(!fetch_and_place(binaries + "/../x", kLinux, "0.154.0", n.get(), &placed, nullptr, &why) &&
              why.kind == "fetch-directory");
        CHECK(place(s.dir, "blocker", "x", sha("x"), &placed, &why));
        CHECK(!place(s.dir + "/blocker/sub", "codex", "x", sha("x"), &placed, &why) && why.kind == "fetch-place");
        CHECK(!place(s.dir, "../codex", "x", sha("x"), &placed, &why) && why.kind == "fetch-directory");
    }
    // A refused fetch places nothing.
    {
        Net n = good();
        n.bodies[kUrl] = "tampered";
        const std::string other = s.dir + "/other-binaries";
        CHECK(!fetch_and_place(other, kLinux, "0.154.0", n.get(), &placed, nullptr, &why) && why.kind == "fetch-digest");
        struct stat st {};
        CHECK(::stat(other.c_str(), &st) != 0);
    }
}

void testPort() {
    Scratch s;
    Note why;
    std::string placed;
    Net n = good();
    const auto fetch = fetch_port(s.dir + "/harness-binaries", n.get());
    CHECK(!fetch("grok", "", &placed, &why) && why.kind == "fetch-not-codex" && n.calls.empty());
    // This machine's platform: the asset of its own target.
    const auto here = this_platform(&why);
    if (!here) {
        CHECK(false);
        return;
    }
    const std::string target = codex_target(*here);
    const std::string archive = tarGz(entry("codex-" + target, '0', kProgram));
    const std::string url = std::string(kCodexDownloads) + "rust-v0.154.0/codex-" + target + ".tar.gz";
    n.bodies[kTag] = release("rust-v0.154.0", {asset("codex-" + target + ".tar.gz", url, "sha256:" + sha(archive))});
    n.bodies[url] = archive;
    CHECK(fetch("codex", "0.154.0", &placed, &why));
    CHECK(placed == s.dir + "/harness-binaries/codex-0.154.0-" + here->os + "-" + here->arch + "/codex");
    CHECK(read(placed) == kProgram);
}

} // namespace

int main(int argc, char** argv) {
    const std::map<std::string, void (*)()> groups = {
        {"release", testRelease}, {"archive", testArchive}, {"place", testPlace}, {"port", testPort},
    };
    if (argc > 1) {
        const auto g = groups.find(argv[1]);
        if (g == groups.end()) {
            std::fprintf(stderr, "vendor_fetch_test: no group %s\n", argv[1]);
            return 2;
        }
        g->second();
    } else {
        for (const auto& [name, run] : groups) {
            (void)name;
            run();
        }
    }
    if (failures > 0) std::fprintf(stderr, "vendor_fetch_test: %d failures\n", failures);
    else std::printf("vendor_fetch_test: every check passed\n");
    return failures == 0 ? 0 : 1;
}
