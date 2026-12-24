// The real files behind app/engine/ai_checks.h, carried from v1.0.80 src/server/ai_health.cpp RealFiles (:180-300).
#include "app/engine/ai_checks.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>

#if !defined(_WIN32)
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <sys/mount.h>
#include <sys/param.h>
#endif

namespace nexus::app::engine {
namespace {

#if defined(__APPLE__)
// Whether `path` is `dir` or inside it.
bool under(const std::string& path, const std::string& dir) {
    return path == dir || (path.size() > dir.size() && path.compare(0, dir.size(), dir) == 0 && path[dir.size()] == '/');
}

std::string home_dir() {
    const char* home = std::getenv("HOME");
    return home != nullptr ? home : "";
}
#endif

class RealFiles final : public AiFileLook {
public:
#if defined(_WIN32)
    int listable(const std::string& dir) override {
        std::error_code ec;
        if (!std::filesystem::exists(dir, ec)) return ENOENT;
        if (!std::filesystem::is_directory(dir, ec)) return ENOTDIR;
        std::filesystem::directory_iterator it(dir, ec);
        return ec ? EACCES : 0;
    }
    int executable(const std::string& path) override {
        std::error_code ec;
        if (!std::filesystem::exists(path, ec)) return ENOENT;
        return std::filesystem::is_regular_file(path, ec) ? 0 : EACCES;
    }
#else
    int listable(const std::string& dir) override {
        const int fd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (fd < 0) return errno;
        DIR* d = ::fdopendir(fd);
        if (d == nullptr) {
            const int e = errno;
            ::close(fd);
            return e;
        }
        errno = 0;
        (void)::readdir(d);
        const int e = errno;
        ::closedir(d);
        return e;
    }
    int executable(const std::string& path) override {
        struct stat st {};
        if (::stat(path.c_str(), &st) != 0) return errno;
        if (!S_ISREG(st.st_mode)) return EACCES;
        return ::access(path.c_str(), X_OK) == 0 ? 0 : errno;
    }
#endif

#if defined(__APPLE__)
    AiPlace place(const std::string& path) override {
        const std::string home = home_dir();
        for (const char* folder : {"/Documents", "/Desktop", "/Downloads"}) {
            if (!home.empty() && under(path, home + folder)) return AiPlace::ProtectedFolder;
        }
        // A volume under /Volumes is told by its mount point alone: an lstat and a statfs of /Volumes/<name> ask macOS
        // privacy nothing (v1 measured it, 2026-12-04), where a look inside it with no grant puts up the prompt.
        const std::string volumes = "/Volumes/";
        if (under(path, "/Volumes") && path.size() > volumes.size()) {
            const std::string mount = path.substr(0, path.find('/', volumes.size()));
            struct stat link {};
            // /Volumes/Macintosh HD is a link to /: the boot volume, which needs no grant.
            if (::lstat(mount.c_str(), &link) == 0 && S_ISLNK(link.st_mode)) return AiPlace::Ordinary;
            struct statfs fs {};
            if (::statfs(mount.c_str(), &fs) == 0 && (fs.f_flags & MNT_LOCAL) == 0) return AiPlace::NetworkVolume;
            return AiPlace::OtherVolume;
        }
        // The nearest directory statfs can look at.
        std::string at = path;
        while (!at.empty()) {
            struct statfs fs {};
            if (::statfs(at.c_str(), &fs) == 0) {
                if ((fs.f_flags & MNT_LOCAL) == 0) return AiPlace::NetworkVolume;
                break;
            }
            const std::size_t slash = at.rfind('/');
            if (slash == std::string::npos || slash == 0) break;
            at.resize(slash);
        }
        return under(path, "/Volumes") ? AiPlace::OtherVolume : AiPlace::Ordinary;
    }
    AiGrant privacy(const std::string& path, AiPlace place) override {
        // TCC's preflight answers what is recorded for this process's responsible process and never prompts: 0 granted,
        // 1 refused, 2 nothing recorded yet. TCC is a private framework, so it is looked up at run time; without it the
        // place is taken as granted, and the log says so once.
        using Preflight = int (*)(CFStringRef, CFDictionaryRef);
        static const Preflight preflight = [] {
            void* tcc = ::dlopen("/System/Library/PrivateFrameworks/TCC.framework/TCC", RTLD_LAZY | RTLD_LOCAL);
            auto f = tcc != nullptr ? reinterpret_cast<Preflight>(::dlsym(tcc, "TCCAccessPreflight")) : nullptr;
            if (f == nullptr) {
                std::fprintf(stderr,
                             "nexus engine: macOS privacy's preflight (TCCAccessPreflight) is not on this Mac: an AI's "
                             "directory on another volume is opened unasked, and may put up a prompt\n");
            }
            return f;
        }();
        if (preflight == nullptr) return AiGrant::Granted;
        const auto ask = [](const char* service) {
            CFStringRef name = CFStringCreateWithCString(nullptr, service, kCFStringEncodingUTF8);
            const int answer = preflight(name, nullptr);
            CFRelease(name);
            return answer == 0 ? AiGrant::Granted : answer == 1 ? AiGrant::Refused : AiGrant::Unasked;
        };
        if (ask("kTCCServiceSystemPolicyAllFiles") == AiGrant::Granted) return AiGrant::Granted;
        switch (place) {
            case AiPlace::OtherVolume: return ask("kTCCServiceSystemPolicyRemovableVolumes");
            case AiPlace::NetworkVolume: return ask("kTCCServiceSystemPolicyNetworkVolumes");
            case AiPlace::ProtectedFolder: {
                const std::string home = home_dir();
                return ask(under(path, home + "/Desktop") ? "kTCCServiceSystemPolicyDesktopFolder"
                           : under(path, home + "/Downloads") ? "kTCCServiceSystemPolicyDownloadsFolder"
                                                              : "kTCCServiceSystemPolicyDocumentsFolder");
            }
            case AiPlace::Ordinary: return AiGrant::Granted;
        }
        return AiGrant::Unasked;
    }
    bool mac() const override { return true; }
#else
    AiPlace place(const std::string&) override { return AiPlace::Ordinary; }
    AiGrant privacy(const std::string&, AiPlace) override { return AiGrant::Granted; }
    bool mac() const override { return false; }
#endif
};

}  // namespace

AiFileLook& real_ai_files() {
    static RealFiles files;
    return files;
}

}  // namespace nexus::app::engine
