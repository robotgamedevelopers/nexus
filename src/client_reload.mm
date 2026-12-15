// Watch the installed application, so replacing it can update a compatible open window.
// Files, signing checks and dyld stay on the watcher thread.
#include "client_reload.h"
#include "client_module_version.h"
#include "client_module_checks.h"
#include "client_reload_attempts.h"

#import <Foundation/Foundation.h>
#import <Security/Security.h>
#include <atomic>
#include <CommonCrypto/CommonDigest.h>
#include <cstring>
#include <mach/mach_vm.h>
#include <mach-o/getsect.h>
#include <mach-o/loader.h>
#include <vector>
#include <dispatch/dispatch.h>
#include <fcntl.h>
#include <cstdio>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <unistd.h>
#include <sys/stat.h>
#include <time.h>

// macOS exports csops but omits its declaration from the public SDK.
extern "C" int csops(pid_t, unsigned, void*, size_t) __attribute__((weak_import));

namespace nexus {
namespace {
using Path = std::filesystem::path;

bool trustedPath(const Path& path, bool directory) {
    struct stat info{};
    return lstat(path.c_str(), &info) == 0 && (directory ? S_ISDIR(info.st_mode) : S_ISREG(info.st_mode)) &&
        (info.st_uid == getuid() || info.st_uid == 0) && !(info.st_mode & 0022);
}

NSDictionary* signingInfo(SecStaticCodeRef code) {
    CFDictionaryRef info = nullptr;
    if (SecCodeCopySigningInformation(code, kSecCSSigningInformation, &info) != errSecSuccess) return nil;
    return CFBridgingRelease(info);
}

bool adHoc(NSDictionary* info) {
    return ([info[(__bridge NSString*)kSecCodeInfoFlags] unsignedIntValue] & kSecCodeSignatureAdhoc) != 0;
}

struct SigningIdentity {
    NSDictionary* host = nil;
    SecRequirementRef requirement = nullptr;

    SigningIdentity() {
        SecCodeRef resident = nullptr;
        if (SecCodeCopySelf(kSecCSDefaultFlags, &resident) != errSecSuccess) return;
        host = signingInfo(resident);
        if (host && !adHoc(host))
            SecCodeCopyDesignatedRequirement(resident, kSecCSDefaultFlags, &requirement);
        CFRelease(resident);
    }
    ~SigningIdentity() { if (requirement) CFRelease(requirement); }
};

bool validPackage(NSURL* url, const SigningIdentity& identity) {
    NSDictionary* host = identity.host;
    NSString* teamKey = (__bridge NSString*)kSecCodeInfoTeamIdentifier;
    if (!host || (!adHoc(host) && !identity.requirement)) return false;
    SecStaticCodeRef code = nullptr;
    OSStatus result = SecStaticCodeCreateWithPath((__bridge CFURLRef)url, kSecCSDefaultFlags, &code);
    if (result == errSecSuccess)
        result = SecStaticCodeCheckValidity(code, kSecCSStrictValidate | kSecCSCheckNestedCode, identity.requirement);
    if (result != errSecSuccess)
        std::fprintf(stderr, "nexus: updated application signature check returned %d\n", int(result));
    NSDictionary* candidate = result == errSecSuccess ? signingInfo(code) : nil;
    if (code) CFRelease(code);
    NSString* idKey = (__bridge NSString*)kSecCodeInfoIdentifier;
    if (![host[idKey] isEqual:candidate[idKey]]) return false;
    if (adHoc(host)) return adHoc(candidate);
    if (host[teamKey]) return [host[teamKey] isEqual:candidate[teamKey]];
    // A local signing certificate may have no Apple team identifier. Pin the leaf in that case.
    NSString* certificates = (__bridge NSString*)kSecCodeInfoCertificates;
    id leaf = [host[certificates] firstObject];
    return leaf && [leaf isEqual:[candidate[certificates] firstObject]];
}

ModuleFile versionOf(const struct stat& st) {
    return {static_cast<std::uint64_t>(st.st_dev), st.st_ino, st.st_size,
            st.st_mtimespec.tv_sec, st.st_mtimespec.tv_nsec, st.st_ctimespec.tv_sec, st.st_ctimespec.tv_nsec};
}

struct PinnedModule {
    int fd;
    struct stat pinned{};

    explicit PinnedModule(const Path& file) : fd(::open(file.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK)) {}
    ~PinnedModule() { if (fd >= 0) ::close(fd); }
    PinnedModule(const PinnedModule&) = delete;
    PinnedModule& operator=(const PinnedModule&) = delete;

    bool capture() {
        return fd >= 0 && fstat(fd, &pinned) == 0 && S_ISREG(pinned.st_mode);
    }

    bool matches(const Path& file) const {
        struct stat current{};
        return lstat(file.c_str(), &current) == 0 && S_ISREG(current.st_mode) &&
               versionOf(pinned) == versionOf(current);
    }
};

bool libraryValidation() {
    constexpr unsigned status = 0; // CS_OPS_STATUS
    constexpr unsigned required = 0x1 | kSecCodeSignatureRuntime | kSecCodeSignatureLibraryValidation;
    unsigned flags = 0;
    return csops && csops(getpid(), status, &flags, sizeof flags) == 0 && (flags & required) == required;
}

std::optional<ModuleHash> verifiedHash(const Path& file, NSString* team) {
    NSURL* url = [NSURL fileURLWithFileSystemRepresentation:file.c_str() isDirectory:NO relativeToURL:nil];
    SecStaticCodeRef code = nullptr;
    if (SecStaticCodeCreateWithPath((__bridge CFURLRef)url, kSecCSDefaultFlags, &code) != errSecSuccess)
        return {};
    NSDictionary* info = SecStaticCodeCheckValidity(code, kSecCSStrictValidate, nullptr) == errSecSuccess
        ? signingInfo(code) : nil;
    CFRelease(code);
    NSData* hash = info[(__bridge NSString*)kSecCodeInfoUnique];
    ModuleHash expected{};
    if (![team isEqual:info[(__bridge NSString*)kSecCodeInfoTeamIdentifier]] || hash.length != expected.size())
        return {};
    [hash getBytes:expected.data() length:expected.size()];
    return expected;
}

// Resolve the entry address only to identify its image. Never reopen the path
// reported by dladdr: that would hash a file rather than the loaded slice.
std::optional<ModuleHash> mappedHash(void* entry) {
    Dl_info info{};
    if (!entry || !dladdr(entry, &info) || !info.dli_fbase) return {};
    const auto* header = static_cast<const mach_header_64*>(info.dli_fbase);
    if (header->magic != MH_MAGIC_64 || header->filetype != MH_BUNDLE) return {};
    const auto* cursor = reinterpret_cast<const std::uint8_t*>(header + 1);
    auto remaining = header->sizeofcmds;
    const segment_command_64* link = nullptr;
    const linkedit_data_command* signature = nullptr;
    for (std::uint32_t i = 0; i < header->ncmds; ++i) {
        if (remaining < sizeof(load_command)) return {};
        const auto* cmd = reinterpret_cast<const load_command*>(cursor);
        if (cmd->cmdsize < sizeof(load_command) || cmd->cmdsize > remaining || cmd->cmdsize % 8) return {};
        if (cmd->cmd == LC_CODE_SIGNATURE && cmd->cmdsize >= sizeof(linkedit_data_command))
            signature = reinterpret_cast<const linkedit_data_command*>(cmd);
        if (cmd->cmd == LC_SEGMENT_64 && cmd->cmdsize >= sizeof(segment_command_64)) {
            const auto* segment = reinterpret_cast<const segment_command_64*>(cmd);
            if (!std::strncmp(segment->segname, SEG_LINKEDIT, sizeof segment->segname)) link = segment;
        }
        remaining -= cmd->cmdsize;
        cursor += cmd->cmdsize;
    }
    if (!link || !signature || signature->dataoff < link->fileoff || !signature->datasize ||
        signature->datasize > 16 * 1024 * 1024) return {};
    unsigned long size = 0;
    const auto* mapped = getsegmentdata(header, SEG_LINKEDIT, &size);
    const auto offset = signature->dataoff - link->fileoff;
    if (!mapped || offset > size || signature->datasize > size - offset) return {};
    // Some images do not map the signature pages. Fail rather than fault or
    // silently fall back to the path in that case.
    std::vector<std::uint8_t> bytes(signature->datasize);
    mach_vm_size_t copied = 0;
    if (mach_vm_read_overwrite(mach_task_self(), reinterpret_cast<mach_vm_address_t>(mapped + offset),
                               bytes.size(), reinterpret_cast<mach_vm_address_t>(bytes.data()), &copied)
            != KERN_SUCCESS || copied != bytes.size()) return {};
    const auto directory = moduleDirectory(bytes);
    if (directory.empty()) return {};
    unsigned char digest[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256(directory.data(), static_cast<CC_LONG>(directory.size()), digest);
    ModuleHash hash{};
    std::memcpy(hash.data(), digest, hash.size());
    return hash;
}

// Keep the module in a private copy while the installer replaces the application.
struct PackageSnapshot {
    Path directory;
    ~PackageSnapshot() {
        std::error_code ignored;
        if (!directory.empty()) std::filesystem::remove_all(directory, ignored);
    }
    NSURL* copy(const Path& app) {
        auto pattern = (Path(NSTemporaryDirectory().fileSystemRepresentation) / "nexus-module.XXXXXX").string();
        if (!mkdtemp(pattern.data())) return nil;
        directory = pattern;
        const auto target = [NSURL fileURLWithFileSystemRepresentation:(directory / "Nexus.app").c_str()
                                                          isDirectory:YES relativeToURL:nil];
        const auto source = [NSURL fileURLWithFileSystemRepresentation:app.c_str() isDirectory:YES relativeToURL:nil];
        return [[NSFileManager defaultManager] copyItemAtURL:source toURL:target error:nil] ? target : nil;
    }
};

bool hashText(const std::string& s) {
    return s.size() == 64 && s.find_first_not_of("0123456789abcdef") == std::string::npos;
}

std::uint64_t nowMs() { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1'000'000; }
}

struct ClientReload::State {
    std::atomic<const ClientModule*> ready{nullptr};
    const SigningIdentity identity;
    dispatch_source_t watcher = nullptr;
    dispatch_semaphore_t stopped = nullptr;
    std::map<std::string, const ClientModule*> revisions;
    // Which install to try, and when to try one that failed again (client_reload_attempts.h). The executable already
    // contains its own renderer at launch.
    ReloadAttempts attempts{NEXUS_CLIENT_REVISION};
    bool retryQueued = false;
    // False once stopped: a retry queued before then does nothing (the state may be gone).
    std::shared_ptr<std::atomic<bool>> live = std::make_shared<std::atomic<bool>>(true);

    // Tries the installed module when it is due, then says how it ended.
    void check(const Path& app, const std::function<void()>& wake) {
        struct stat stamp{};
        std::string revision;
        if (!installed(app, &stamp, &revision) || !attempts.due(revision, stamp.st_ino, nowMs())) return;
        attempts.ended(attempt(app, revision, wake), nowMs());
    }

    // The installed marker's revision, when its app, folders and marker are the person's and well formed.
    bool installed(const Path& app, struct stat* stamp, std::string* revision) {
        const Path contents = app / "Contents", resources = contents / "Resources";
        const Path marker = resources / "client-module.txt";
        if (!trustedPath(app, true) || !trustedPath(contents, true) ||
                !trustedPath(resources, true) || !trustedPath(marker, false)) return false;
        if (lstat(marker.c_str(), stamp) != 0) return false;
        std::ifstream in(marker);
        std::string abi;
        return std::getline(in, abi) && std::getline(in, *revision) && hashText(abi) && hashText(*revision);
    }

    ReloadOutcome attempt(const Path& app, const std::string& revision, const std::function<void()>& wake) {
        std::ifstream in(app / "Contents" / "Resources" / "client-module.txt");
        std::string abi, again;
        if (!std::getline(in, abi) || !std::getline(in, again) || again != revision) return ReloadOutcome::Failed;
        if (abi != NEXUS_CLIENT_COMPATIBILITY) {
            std::fprintf(stderr, "nexus: native update needs a new client host; keeping the open window\n");
            return ReloadOutcome::Incompatible;
        }
        PackageSnapshot snapshot;
        NSURL* package = snapshot.copy(app);
        if (!package) return ReloadOutcome::Failed;
        const Path sealed = Path(package.fileSystemRepresentation) / "Contents";
        const Path directory = sealed / "PlugIns";
        const Path file = directory / ("nexus-client-" + revision + ".bundle");
        PinnedModule pinned(file);
        if (!pinned.capture() || !validPackage(package, identity)) {
            std::fprintf(stderr, "nexus: native update failed package verification\n");
            return ReloadOutcome::Failed;
        }
        std::ifstream confirmed(sealed / "Resources" / "client-module.txt");
        std::string confirmedAbi, confirmedRevision;
        if (!std::getline(confirmed, confirmedAbi) || !std::getline(confirmed, confirmedRevision) ||
                confirmedAbi != abi || confirmedRevision != revision ||
                !trustedPath(directory, true) || !trustedPath(file, false)) return ReloadOutcome::Failed;
        if (const auto found = revisions.find(revision); found != revisions.end()) {
            ready.store(found->second);
            wake();
            return ReloadOutcome::Loaded;
        }
        NSString* team = identity.host[(__bridge NSString*)kSecCodeInfoTeamIdentifier];
        const auto expected = team.length ? verifiedHash(file, team) : std::optional<ModuleHash>{};
        void* library = nullptr;
        void* entry = nullptr;
        const auto check = [&] { return pinned.matches(file) && (!team.length || libraryValidation()); };
        const auto open = [&] {
            library = dlopen(file.c_str(), RTLD_NOW | RTLD_LOCAL | RTLD_FIRST);
            if (!library) {
                std::fprintf(stderr, "nexus: could not load the native client module: %s\n", dlerror());
                return false;
            }
            entry = dlsym(library, "nexusClientModule");
            return true;
        };
        const auto activate = [&] {
            const auto load = reinterpret_cast<GetClientModule>(entry);
            const auto* api = load ? load() : nullptr;
            if (!api || !api->compatibility || abi != api->compatibility || !api->revision || revision != api->revision || !api->begin || !api->event || !api->build || !api->wantsFrame) {
                std::fprintf(stderr, "nexus: native module has an incompatible entry point\n");
                return ReloadOutcome::Incompatible;
            }
            // Previous revisions stay mapped: existing Prax nodes can retain callbacks into them.
            revisions.emplace(revision, api);
            ready.store(api);
            std::fprintf(stderr, "nexus: native client module %.12s ready\n", revision.c_str());
            wake();
            return ReloadOutcome::Loaded;
        };
        const auto result = attemptModule(team.length != 0, expected, check, open,
                                          [&] { return mappedHash(entry); }, activate);
        if (result != ReloadOutcome::Loaded && library) dlclose(library);
        if (result == ReloadOutcome::Failed)
            std::fprintf(stderr, "nexus: cannot verify loaded client module or host library validation\n");
        return result;
    }
};

ClientReload::ClientReload() : state_(std::make_unique<State>()) {}
ClientReload::~ClientReload() { stop(); }

void ClientReload::start(std::function<void()> wake) {
    if (state_->watcher) return;
    const Path app([[NSBundle mainBundle] bundleURL].fileSystemRepresentation);
    // The installer atomically replaces the app directory. Watch its parent, which survives the swap.
    const int directory = ::open(app.parent_path().c_str(), O_EVTONLY | O_CLOEXEC);
    if (directory < 0) return;
    auto queue = dispatch_queue_create("nexus.client-update", DISPATCH_QUEUE_SERIAL);
    auto watcher = dispatch_source_create(DISPATCH_SOURCE_TYPE_VNODE, directory,
        DISPATCH_VNODE_WRITE | DISPATCH_VNODE_RENAME, queue);
    if (!watcher) { ::close(directory); return; }
    state_->watcher = watcher;
    auto stopped = state_->stopped = dispatch_semaphore_create(0);
    // A check, then a retry queued when one failed that may load later (client_reload_attempts.h): one at a time.
    State* state = state_.get();
    auto live = state->live;
    __block dispatch_block_t check = nullptr;
    dispatch_block_t retry = ^{
        if (!live->load()) return;
        state->retryQueued = false;
        check();
    };
    check = ^{
        @autoreleasepool { state->check(app, wake); }
        const auto wait = state->attempts.retryIn(nowMs());
        if (wait && !state->retryQueued) {
            state->retryQueued = true;
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, std::int64_t(*wait) * NSEC_PER_MSEC), queue, retry);
        }
    };
    dispatch_source_set_event_handler(watcher, check);
    dispatch_source_set_cancel_handler(watcher, ^{
        check = nil;
        ::close(directory);
        dispatch_semaphore_signal(stopped);
    });
    dispatch_resume(watcher);
    dispatch_async(queue, check);
}

void ClientReload::stop() {
    if (!state_->watcher) return;
    state_->live->store(false);
    dispatch_source_cancel(state_->watcher);
    dispatch_semaphore_wait(state_->stopped, DISPATCH_TIME_FOREVER);
    state_->watcher = nullptr;
    state_->stopped = nullptr;
}
const ClientModule* ClientReload::current() const { return state_->ready.load(); }
}
