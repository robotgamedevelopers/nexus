// nexus application, layer A1: dynamic module loading (dlopen/LoadLibraryW) and manifest/record compatibility.
#include "app/runtime/loader.h"

#include <algorithm>
#include <cstring>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#else
#  include <cerrno>
#  include <dlfcn.h>
#  include <sys/stat.h>
#endif

namespace nexus::app::runtime {
namespace {

using core::platform::Code;
using core::platform::Status;

Status fail(Code code, std::string what, int os_error = 0) {
    return Status{code, os_error, std::move(what)};
}

bool contains_version(const std::vector<std::uint32_t>& versions, std::uint32_t v) {
    return std::find(versions.begin(), versions.end(), v) != versions.end();
}

Code code_from_int(int rc) {
    switch (rc) {
        case static_cast<int>(Code::invalid): return Code::invalid;
        case static_cast<int>(Code::not_found): return Code::not_found;
        case static_cast<int>(Code::busy): return Code::busy;
        case static_cast<int>(Code::exists): return Code::exists;
        case static_cast<int>(Code::too_long): return Code::too_long;
        case static_cast<int>(Code::closed): return Code::closed;
        default: return Code::os;
    }
}

void close_native_library(void* handle) {
    if (handle == nullptr) return;
#if defined(_WIN32)
    ::FreeLibrary(static_cast<HMODULE>(handle));
#else
    ::dlclose(handle);
#endif
}

template <typename Fn>
Status resolve_symbol(void* handle, const char* name, Fn& out) {
    out = nullptr;
#if defined(_WIN32)
    ::SetLastError(0);
    FARPROC sym = ::GetProcAddress(static_cast<HMODULE>(handle), name);
    if (sym == nullptr) {
        const int err = static_cast<int>(::GetLastError());
        return fail(Code::invalid, std::string("app load: missing required symbol ") + name, err);
    }
    static_assert(sizeof(sym) == sizeof(out), "function pointer size mismatch");
    std::memcpy(&out, &sym, sizeof(out));
    return Status{};
#else
    ::dlerror();
    void* sym = ::dlsym(handle, name);
    const char* err = ::dlerror();
    if (sym == nullptr || err != nullptr) {
        const std::string detail = err != nullptr ? err : "symbol resolved to null";
        return fail(Code::invalid, std::string("app load: missing required symbol ") + name + ": " + detail);
    }
    static_assert(sizeof(sym) == sizeof(out), "function pointer size mismatch");
    std::memcpy(&out, &sym, sizeof(out));
    return Status{};
#endif
}

Status open_native_library(const std::string& path, void*& out_handle) {
    out_handle = nullptr;
    if (path.empty()) return fail(Code::invalid, "app load: empty module path");
    if (path.find('\0') != std::string::npos) return fail(Code::invalid, "app load: NUL byte in module path");
#if defined(_WIN32)
    if (path.find('/') == std::string::npos && path.find('\\') == std::string::npos) {
        return fail(Code::invalid, "app load: bare module filename without path separator refused: " + path);
    }
    const int needed = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.c_str(), -1, nullptr, 0);
    if (needed <= 0) {
        return fail(Code::invalid, "app load: invalid UTF-8 in module path", static_cast<int>(::GetLastError()));
    }
    std::wstring wide(static_cast<std::size_t>(needed), L'\0');
    if (::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.c_str(), -1, wide.data(), needed) <= 0) {
        return fail(Code::invalid, "app load: UTF-16 conversion failed", static_cast<int>(::GetLastError()));
    }
    const DWORD attrs = ::GetFileAttributesW(wide.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        const DWORD err = ::GetLastError();
        const Code c = (err == ERROR_MOD_NOT_FOUND || err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
                           ? Code::not_found
                           : Code::os;
        return fail(c, "app load: module path not found: " + path, static_cast<int>(err));
    }
    if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        return fail(Code::invalid, "app load: symlink/reparse module path refused: " + path);
    }
    if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return fail(Code::invalid, "app load: module path is not a regular file: " + path);
    }
    HMODULE mod = ::LoadLibraryW(wide.c_str());
    if (mod == nullptr) {
        const DWORD err = ::GetLastError();
        const Code c = (err == ERROR_MOD_NOT_FOUND || err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
                           ? Code::not_found
                           : Code::os;
        return fail(c, "app load: LoadLibraryW failed for " + path, static_cast<int>(err));
    }
    out_handle = static_cast<void*>(mod);
    return Status{};
#else
    ::dlerror();
#if defined(__APPLE__) && defined(__has_feature)
#  if __has_feature(address_sanitizer)
    // Apple ASan keeps __asan_globals shadow across dlclose when a later dlopen reuses the VM address.
    const int dlopen_flags = RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE;
#  else
    const int dlopen_flags = RTLD_NOW | RTLD_LOCAL;
#  endif
#else
    const int dlopen_flags = RTLD_NOW | RTLD_LOCAL;
#endif
    if (path.find('/') == std::string::npos) {
        return fail(Code::invalid, "app load: bare module filename without path separator refused: " + path);
    }
    struct stat lst {};
    if (::lstat(path.c_str(), &lst) != 0) {
        const int err = errno;
        const Code c = (err == ENOENT || err == ENOTDIR) ? Code::not_found : Code::os;
        return fail(c, "app load: lstat failed for " + path + ": " + std::strerror(err), err);
    }
    if (S_ISLNK(lst.st_mode)) {
        return fail(Code::invalid, "app load: symlink module path refused: " + path);
    }
    if (!S_ISREG(lst.st_mode)) {
        return fail(Code::invalid, "app load: module path is not a regular file: " + path);
    }
    void* mod = ::dlopen(path.c_str(), dlopen_flags);
    if (mod == nullptr) {
        const char* err = ::dlerror();
        const std::string detail = err != nullptr ? err : "unknown dlopen failure";
        return fail(Code::not_found, "app load: dlopen failed for " + path + ": " + detail);
    }
    out_handle = mod;
    return Status{};
#endif
}

}  // namespace

core::interface::Manifest AppManifest::to_core_manifest() const {
    core::interface::Manifest m;
    m.major = core_major;
    m.min_minor = core_min_minor;
    m.minor = core_minor;
    m.schema_build = schema_build;
    m.min_readable_state_epoch = record_versions_read.empty()
                                     ? record_write
                                     : *std::min_element(record_versions_read.begin(), record_versions_read.end());
    m.current_state_epoch = record_write;
    return m;
}

core::interface::Hello AppManifest::to_hello(core::interface::Side side) const {
    core::interface::Hello h;
    h.side = side;
    h.major = core_major;
    h.min_minor = core_min_minor;
    h.minor = core_minor;
    h.schema_build = schema_build;
    h.min_readable_state_epoch = record_versions_read.empty()
                                     ? record_write
                                     : *std::min_element(record_versions_read.begin(), record_versions_read.end());
    h.current_state_epoch = record_write;
    return h;
}

Status manifest_from_c(const NexusAppManifest* raw, AppManifest& out) {
    out = AppManifest{};
    if (raw == nullptr) return fail(Code::invalid, "app manifest: null manifest pointer");
    if (raw->struct_size < sizeof(NexusAppManifest)) {
        return fail(Code::invalid, "app manifest: struct_size " + std::to_string(raw->struct_size) +
                                       " smaller than expected " + std::to_string(sizeof(NexusAppManifest)));
    }
    if (raw->abi_version != NEXUS_APP_ABI_VERSION) {
        return fail(Code::invalid, "app manifest: abi version mismatch: module " + std::to_string(raw->abi_version) +
                                       " != runtime " + std::to_string(NEXUS_APP_ABI_VERSION));
    }
    constexpr std::size_t kMaxAppVersionLen = 256u;
    constexpr std::size_t kMaxManifestRecordVersions = 4096u;
    if (raw->app_version == nullptr || raw->app_version[0] == '\0') {
        return fail(Code::invalid, "app manifest: empty app_version");
    }
    std::size_t app_ver_len = 0;
    while (app_ver_len <= kMaxAppVersionLen && raw->app_version[app_ver_len] != '\0') {
        ++app_ver_len;
    }
    if (app_ver_len > kMaxAppVersionLen) {
        return fail(Code::invalid, "app manifest: app_version exceeds maximum length");
    }
    if (raw->record_versions_read_count > kMaxManifestRecordVersions) {
        return fail(Code::invalid, "app manifest: record_versions_read_count exceeds limit");
    }
    if (raw->record_versions_written_count > kMaxManifestRecordVersions) {
        return fail(Code::invalid, "app manifest: record_versions_written_count exceeds limit");
    }
    if (raw->record_versions_read_count > 0 && raw->record_versions_read == nullptr) {
        return fail(Code::invalid, "app manifest: non-zero read count with null array");
    }
    if (raw->record_versions_written_count > 0 && raw->record_versions_written == nullptr) {
        return fail(Code::invalid, "app manifest: non-zero written count with null array");
    }
    out.abi_version = raw->abi_version;
    out.core_major = raw->core_major;
    out.core_min_minor = raw->core_min_minor;
    out.core_minor = raw->core_minor;
    out.schema_build = raw->schema_build;
    out.app_version.assign(raw->app_version, app_ver_len);
    if (raw->record_versions_read_count > 0) {
        out.record_versions_read.assign(raw->record_versions_read,
                                        raw->record_versions_read + raw->record_versions_read_count);
    }
    if (raw->record_versions_written_count > 0) {
        out.record_versions_written.assign(raw->record_versions_written,
                                           raw->record_versions_written + raw->record_versions_written_count);
    }
    out.record_write = raw->record_write;
    return Status{};
}

Status check_app_manifest(const AppManifest& manifest, std::uint32_t core_major, std::uint32_t core_minor,
                          std::uint64_t expected_schema_build) {
    if (manifest.abi_version != NEXUS_APP_ABI_VERSION) {
        return fail(Code::invalid, "app manifest: abi version mismatch: module " +
                                       std::to_string(manifest.abi_version) + " != runtime " +
                                       std::to_string(NEXUS_APP_ABI_VERSION));
    }
    if (manifest.app_version.empty()) return fail(Code::invalid, "app manifest: empty app_version");
    if (Status s = core::interface::check_manifest(manifest.to_core_manifest(), core_major, core_minor); !s.ok()) {
        return s;
    }
    if (expected_schema_build != 0 && manifest.schema_build != expected_schema_build) {
        return fail(Code::invalid, "app manifest: schema build mismatch: module " +
                                       std::to_string(manifest.schema_build) + " != core " +
                                       std::to_string(expected_schema_build));
    }
    if (manifest.record_versions_read.empty()) {
        return fail(Code::invalid, "app manifest: record_versions_read must not be empty");
    }
    if (manifest.record_write == 0 ||
        !contains_version(manifest.record_versions_read, manifest.record_write)) {
        return fail(Code::invalid, "app manifest: module cannot read its own write record version " +
                                       std::to_string(manifest.record_write));
    }
    for (std::uint32_t wv : manifest.record_versions_written) {
        if (wv == 0 || !contains_version(manifest.record_versions_read, wv)) {
            return fail(Code::invalid, "app manifest: invalid or unreadable written record version " +
                                           std::to_string(wv));
        }
    }
    return Status{};
}

Status check_record_readability(const AppManifest& reader, const AppManifest& writer) {
    if (writer.record_write != 0 && !contains_version(reader.record_versions_read, writer.record_write)) {
        return fail(Code::invalid, "app record compat: reader (" + reader.app_version +
                                       ") does not support record version " + std::to_string(writer.record_write) +
                                       " written by (" + writer.app_version + ")");
    }
    for (std::uint32_t v : writer.record_versions_written) {
        if (!contains_version(reader.record_versions_read, v)) {
            return fail(Code::invalid, "app record compat: reader (" + reader.app_version +
                                           ") does not support record version " + std::to_string(v) +
                                           " written by (" + writer.app_version + ")");
        }
    }
    return Status{};
}

Status check_swap_compatibility(const AppManifest& current, const AppManifest& candidate, bool require_rollback) {
    if (Status s = check_app_manifest(candidate, current.core_major, current.core_minor, 0); !s.ok()) return s;
    if (Status s = check_record_readability(candidate, current); !s.ok()) return s;
    if (require_rollback) {
        if (Status s = check_record_readability(current, candidate); !s.ok()) return s;
    }
    return Status{};
}

AppModule::AppModule(AppModule&& other) noexcept
    : handle_(other.handle_),
      path_(std::move(other.path_)),
      manifest_(std::move(other.manifest_)),
      run_server_(other.run_server_),
      run_window_(other.run_window_) {
    other.handle_ = nullptr;
    other.run_server_ = nullptr;
    other.run_window_ = nullptr;
}

AppModule& AppModule::operator=(AppModule&& other) noexcept {
    if (this != &other) {
        reset();
        handle_ = other.handle_;
        path_ = std::move(other.path_);
        manifest_ = std::move(other.manifest_);
        run_server_ = other.run_server_;
        run_window_ = other.run_window_;
        other.handle_ = nullptr;
        other.run_server_ = nullptr;
        other.run_window_ = nullptr;
    }
    return *this;
}

AppModule::~AppModule() { reset(); }

void AppModule::reset() {
    close_native_library(handle_);
    handle_ = nullptr;
    path_.clear();
    manifest_ = AppManifest{};
    run_server_ = nullptr;
    run_window_ = nullptr;
}

Status AppModule::load(const std::string& path, AppModule& out, std::uint32_t core_major, std::uint32_t core_minor,
                       std::uint64_t expected_schema_build) {
    out.reset();
    void* raw_handle = nullptr;
    if (Status s = open_native_library(path, raw_handle); !s.ok()) return s;

    auto cleanup_on_fail = [&](Status err) {
        close_native_library(raw_handle);
        return err;
    };

    NexusAppManifestFn manifest_fn = nullptr;
    NexusAppRunFn run_server_fn = nullptr;
    NexusAppRunFn run_window_fn = nullptr;
    if (Status s = resolve_symbol(raw_handle, NEXUS_APP_SYM_MANIFEST, manifest_fn); !s.ok()) {
        return cleanup_on_fail(std::move(s));
    }
    if (Status s = resolve_symbol(raw_handle, NEXUS_APP_SYM_RUN_SERVER, run_server_fn); !s.ok()) {
        return cleanup_on_fail(std::move(s));
    }
    if (Status s = resolve_symbol(raw_handle, NEXUS_APP_SYM_RUN_WINDOW, run_window_fn); !s.ok()) {
        return cleanup_on_fail(std::move(s));
    }

    AppManifest parsed;
    if (Status s = manifest_from_c(manifest_fn(), parsed); !s.ok()) return cleanup_on_fail(std::move(s));
    if (Status s = check_app_manifest(parsed, core_major, core_minor, expected_schema_build); !s.ok()) {
        return cleanup_on_fail(std::move(s));
    }

    out.handle_ = raw_handle;
    out.path_ = path;
    out.manifest_ = std::move(parsed);
    out.run_server_ = run_server_fn;
    out.run_window_ = run_window_fn;
    return Status{};
}

Status AppModule::run(core::interface::Side side, const core::platform::Handle& connection, bool expect_handover,
                      std::uint32_t expected_held, std::uint64_t heartbeat_timeout_ms) const {
    if (!valid()) return fail(Code::invalid, "app run: no module loaded");
    if (!connection.valid()) return fail(Code::invalid, "app run: invalid connection handle");

    NexusAppRunOptions opts{};
    opts.struct_size = static_cast<std::uint32_t>(sizeof(NexusAppRunOptions));
    opts.abi_version = NEXUS_APP_ABI_VERSION;
    opts.connection_handle = connection.get();
    opts.flags = expect_handover ? NEXUS_APP_FLAG_EXPECT_HANDOVER : 0u;
    opts.expected_held = expected_held;
    opts.heartbeat_timeout_ms = heartbeat_timeout_ms;

    NexusAppRunFn fn = side == core::interface::Side::server ? run_server_ : run_window_;
    if (fn == nullptr) return fail(Code::invalid, "app run: missing side entry point");

    const int rc = fn(&opts);
    if (rc == 0) return Status{};
    opts.error_buf[sizeof(opts.error_buf) - 1] = '\0';
    const std::string detail = opts.error_buf[0] != '\0' ? std::string(opts.error_buf) : "module returned failure";
    return fail(code_from_int(rc), detail);
}

}  // namespace nexus::app::runtime
