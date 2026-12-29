#include "app/engine/shell_setup.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string_view>
#include <system_error>

#include "app/engine/walled_runner.h"

#if !defined(_WIN32)
#include <pwd.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace nexus::app::engine {

const char* const kShellSystemPath = "/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin";

namespace {

constexpr const char* kMark = "nexus-room-path:";

std::vector<std::string> folders_of(const std::string& path) {
    std::vector<std::string> out;
    std::size_t at = 0;
    while (at <= path.size()) {
        const std::size_t end = std::min(path.find(':', at), path.size());
        out.push_back(path.substr(at, end - at));
        at = end + 1;
    }
    return out;
}

std::string joined(const std::vector<std::string>& folders) {
    std::string out;
    for (const std::string& f : folders) out += (out.empty() ? "" : ":") + f;
    return out;
}

bool under(const std::string& path, const std::string& root) {
    return path == root || root == "/" || (path.size() > root.size() && path.compare(0, root.size(), root) == 0 &&
                                           path[root.size()] == '/');
}

}  // namespace

std::string shell_path_from(const std::string& said) {
    std::string found;
    const std::string mark = std::string("\n") + kMark;
    if (const std::size_t at = said.rfind(mark); at != std::string::npos) found = said.substr(at + mark.size());
    std::vector<std::string> out;
    for (const std::string& part : {found, std::string(kShellSystemPath)}) {
        for (const std::string& f : folders_of(part)) {
            // Only absolute folders: a relative one (".") would follow the shell's working directory.
            if (f.empty() || f[0] != '/' || f.find('\n') != std::string::npos || f.find('\0') != std::string::npos ||
                std::find(out.begin(), out.end(), f) != out.end()) {
                continue;
            }
            out.push_back(f);
        }
    }
    return joined(out);
}

std::string login_shell_path(const std::string& shell, const std::string& home, const std::string& user,
                             const std::atomic<bool>& cancel, int timeout_ms, bool login) {
#if defined(_WIN32)
    (void)cancel;
    (void)timeout_ms;
    (void)login;
    (void)shell;
    (void)home;
    (void)user;
    return {};
#else
    if (shell.empty() || shell[0] != '/' || ::access(shell.c_str(), X_OK) != 0) return {};
    // The walled runner's own way of running a program, with no wall: it ends what the shell's startup left holding its
    // output, and hears a cancel.
    WalledPreparedSpawn run;
    run.unwalled = true;
    run.argv = {shell, "-c", std::string("printf \"\\n%s%s\" ") + kMark + " \"$PATH\""};
    const auto name = fs::path(shell).filename();
    if (login && name != "csh" && name != "tcsh") run.argv.insert(run.argv.begin() + 1, "-l");
    run.base_environment = {"HOME=" + home, std::string("PATH=") + kShellSystemPath, "LANG=en_US.UTF-8",
                            "USER=" + user, "LOGNAME=" + user, "SHELL=" + shell};
    run.working_directory = "/";
    const auto start = std::chrono::steady_clock::now();
    WalledBackendCallbacks with;
    with.now_ms = [start]() {
        return 1ULL + static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now() - start).count());
    };
    std::string said;
    with.on_raw_chunk = [&said](WalledStreamKind stream, std::string_view chunk) {
        if (stream == WalledStreamKind::Stdout && said.size() < 1u << 20) said.append(chunk);
    };
    WalledBackendOutcome out;
    const auto st = make_os_walled_process_backend()->execute(run, {}, timeout_ms, cancel, with, out);
    if (!st.ok() || !out.launched || out.timed_out || out.cancelled) return {};
    return shell_path_from(said);
#endif
}

std::string with_developer_bin(const std::string& path, const std::string& developer_dir) {
    if (developer_dir.empty()) return path;
    std::error_code ec;
    const fs::path bin = fs::canonical(fs::path(developer_dir), ec) / "usr" / "bin";
    if (ec || !fs::is_directory(bin, ec)) return path;
    std::vector<std::string> folders = folders_of(path);
    folders.erase(std::remove(folders.begin(), folders.end(), bin.string()), folders.end());
    folders.insert(std::find(folders.begin(), folders.end(), "/usr/bin"), bin.string());
    return joined(folders);
}

std::vector<std::string> toolchain_reads(const std::string& path, const std::vector<std::string>& system,
                                         const std::function<bool(const std::string&)>& granted) {
    auto in_system = [&](const std::string& d) {
        return std::any_of(system.begin(), system.end(), [&](const std::string& s) { return under(d, s); });
    };
    std::vector<std::string> reads;
    auto add = [&](const fs::path& p) {
        const std::string d = p.string();
        const std::string parent = p.parent_path().string();
        if (d == "/" || parent == "/" || parent == "/Users" || parent == "/Volumes" || parent == "/home") return;
        std::error_code ec;
        if (in_system(d) || std::find(reads.begin(), reads.end(), d) != reads.end() || !fs::is_directory(p, ec) ||
            !granted(d)) {
            return;
        }
        reads.push_back(d);
    };
    for (const std::string& folder : folders_of(path)) {
        std::error_code ec;
        if (folder.empty() || folder[0] != '/') continue;
        const fs::path d = fs::canonical(fs::path(folder), ec);
        if (ec || !fs::is_directory(d, ec)) continue;
        if (in_system(d.string()) || !granted(d.string())) continue;
        add(d);
        std::vector<fs::path> links;
        for (fs::directory_iterator it(d, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
             it.increment(ec)) {
            std::error_code link_ec;
            if (it->is_symlink(link_ec)) links.push_back(it->path());
        }
        std::sort(links.begin(), links.end());
        for (const fs::path& link : links) {
            std::error_code link_ec;
            const fs::path target = fs::canonical(link, link_ec);
            if (link_ec) continue;
            // A link into a folder beside the PATH folder (sdk/bin/dotnet -> sdk/dotnet-10/dotnet) is that toolchain;
            // elsewhere only a program in a toolchain's own bin, the toolchain the folder above it.
            const std::string beside = d.parent_path().string();
            if (under(target.string(), beside) && !under(target.string(), d.string())) {
                const fs::path rel = target.lexically_relative(d.parent_path());
                if (!rel.empty() && rel.begin() != rel.end()) add(d.parent_path() / *rel.begin());
            } else if (target.parent_path().filename() == "bin") {
                add(target.parent_path().parent_path());
            }
        }
    }
    // A grant inside another adds nothing.
    std::vector<std::string> out;
    for (const std::string& r : reads) {
        if (std::none_of(reads.begin(), reads.end(), [&](const std::string& o) { return o != r && under(r, o); })) {
            out.push_back(r);
        }
    }
    return out;
}

std::string ShellPath::get(const std::atomic<bool>& cancel) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!path_.empty()) return path_;
#if defined(_WIN32)
    path_ = kShellSystemPath;
#else
    std::string shell, home, user;
    struct passwd pw {};
    struct passwd* found = nullptr;
    std::vector<char> buf(16384);
    if (::getpwuid_r(::getuid(), &pw, buf.data(), buf.size(), &found) == 0 && found != nullptr) {
        shell = pw.pw_shell != nullptr ? pw.pw_shell : "";
        home = pw.pw_dir != nullptr ? pw.pw_dir : "";
        user = pw.pw_name != nullptr ? pw.pw_name : "";
    }
    // Each folder by its real path: the wall grants real paths, and follows no link in a folder it does not grant.
    std::vector<std::string> real;
    const std::string said = login_shell_path(shell, home, user, cancel);
    for (const std::string& f : folders_of(said.empty() ? std::string(kShellSystemPath) : said)) {
        std::error_code ec;
        const fs::path c = fs::canonical(fs::path(f), ec);
        const std::string d = !ec && fs::is_directory(c, ec) ? c.string() : f;
        if (std::find(real.begin(), real.end(), d) == real.end()) real.push_back(d);
    }
    std::string path = joined(real);
#if defined(__APPLE__)
    std::error_code ec;
    const fs::path link = "/var/db/xcode_select_link";
    const fs::path target = fs::read_symlink(link, ec);
    if (!ec) path = with_developer_bin(path, (link.parent_path() / target).string());
#endif
    if (cancel.load()) return path;  // the call it was asked for is over; the next one works it out
    if (said.empty() && ++failed_ < 3) return path;
    path_ = path;
#endif
    return path_;
}

}  // namespace nexus::app::engine
