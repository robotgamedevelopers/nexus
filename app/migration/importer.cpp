// The side-by-side importer: the v1 reader, the v2 root guard and sink, a run, and the state a directory is in.
// importer.h says what each part holds.
#include "importer.h"

#include "v1_parsers.h"

#include "../store/fs.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <functional>
#include <set>
#include <utility>

#if !defined(_WIN32)
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::migration {

namespace {

Status from_store(const store::Status& st, std::string_view what) {
    if (st.is_ok()) return Status::Ok();
    if (st.code() == store::Status::Code::Refused) return Status::Refused(std::string(what) + ": " + st.message());
    return Status::IoError(std::string(what) + ": " + st.message());
}

// Splits a relative path into components, refusing absolute paths and "", "." and ".." components.
bool split_rel(std::string_view rel, std::vector<std::string>& parts) {
    parts.clear();
    if (rel.empty()) return true;
    if (rel.front() == '/') return false;
    std::size_t start = 0;
    while (start <= rel.size()) {
        const std::size_t slash = rel.find('/', start);
        const std::size_t end = slash == std::string_view::npos ? rel.size() : slash;
        const std::string_view part = rel.substr(start, end - start);
        if (part.empty() || part == "." || part == "..") return false;
        if (part.find('\0') != std::string_view::npos) return false;
        parts.emplace_back(part);
        if (slash == std::string_view::npos) break;
        start = slash + 1;
    }
    return true;
}

#if !defined(_WIN32)
class Fd {
public:
    explicit Fd(int fd = -1) : fd_(fd) {}
    ~Fd() {
        if (fd_ >= 0) ::close(fd_);
    }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    Fd(Fd&& o) noexcept : fd_(o.release()) {}
    Fd& operator=(Fd&& o) noexcept {
        if (this != &o) {
            if (fd_ >= 0) ::close(fd_);
            fd_ = o.release();
        }
        return *this;
    }
    int get() const { return fd_; }
    int release() {
        const int fd = fd_;
        fd_ = -1;
        return fd;
    }

private:
    int fd_;
};

std::string errno_text(int e) { return std::string(std::strerror(e)); }

// The canonical absolute form of an existing directory, or of a not-yet-existing last component under an existing
// parent. `exists` says which.
Status canonical_dir(const std::string& path, std::string& out, bool& exists) {
    exists = false;
    if (path.empty()) return Status::Refused("empty path");
    char buf[PATH_MAX];
    if (::realpath(path.c_str(), buf) != nullptr) {
        struct stat st{};
        if (::stat(buf, &st) != 0) return Status::IoError("stat " + path + ": " + errno_text(errno));
        if (!S_ISDIR(st.st_mode)) return Status::Refused(path + " is not a directory");
        out = buf;
        exists = true;
        return Status::Ok();
    }
    if (errno != ENOENT) return Status::IoError("resolve " + path + ": " + errno_text(errno));
    std::string trimmed = path;
    while (trimmed.size() > 1 && trimmed.back() == '/') trimmed.pop_back();
    const std::size_t slash = trimmed.rfind('/');
    const std::string parent = slash == std::string::npos ? "." : (slash == 0 ? "/" : trimmed.substr(0, slash));
    const std::string leaf = slash == std::string::npos ? trimmed : trimmed.substr(slash + 1);
    if (leaf.empty() || leaf == "." || leaf == "..") return Status::Refused("refusing path " + path);
    if (::realpath(parent.c_str(), buf) == nullptr) {
        return Status::Refused("the directory above " + path + " does not exist");
    }
    out = std::string(buf) + (std::string(buf) == "/" ? "" : "/") + leaf;
    // realpath said ENOENT, so anything here is a symbolic link to nowhere: never made into, never followed.
    struct stat lst{};
    if (::lstat(out.c_str(), &lst) == 0) return Status::Refused(path + " is a symbolic link to nothing");
    return Status::Ok();
}
#endif

bool lexically_within(const std::string& root, const std::string& path) {
    if (path == root) return true;
    if (root == "/") return true;
    return path.size() > root.size() && path.compare(0, root.size(), root) == 0 && path[root.size()] == '/';
}

// ---- The root guard ----

class RootedFs final : public store::Fs {
public:
    RootedFs(store::Fs& inner, std::string root) : inner_(inner), root_(std::move(root)) {}

    store::Status make_dir(const std::string& dir) override {
        if (!inside(dir)) return refuse(dir);
        return inner_.make_dir(dir);
    }
    store::Status list(const std::string& dir, std::vector<std::string>& names) override {
        if (!inside(dir)) return refuse(dir);
        return inner_.list(dir, names);
    }
    store::Status read_whole(const std::string& path, store::Bytes& out) override {
        if (!inside(path)) return refuse(path);
        return inner_.read_whole(path, out);
    }
    store::Status write_new(const std::string& path, store::ByteSpan data) override {
        if (!inside(path) || path == root_) return refuse(path);
        return inner_.write_new(path, data);
    }
    store::Status sync_with_new_file(store::AppendFile& append, const std::string& path,
                                     store::ByteSpan data) override {
        if (!inside(path) || path == root_) return refuse(path);
        return inner_.sync_with_new_file(append, path, data);
    }
    store::Status rename(const std::string& from, const std::string& to) override {
        if (!inside(from) || from == root_) return refuse(from);
        if (!inside(to) || to == root_) return refuse(to);
        return inner_.rename(from, to);
    }
    store::Status remove(const std::string& path) override {
        if (!inside(path) || path == root_) return refuse(path);
        return inner_.remove(path);
    }
    store::Status sync_dir(const std::string& dir) override {
        if (!inside(dir)) return refuse(dir);
        return inner_.sync_dir(dir);
    }
    store::Status open_append(const std::string& path, std::unique_ptr<store::AppendFile>& out,
                              std::uint64_t* size_out) override {
        if (!inside(path) || path == root_) return refuse(path);
        return inner_.open_append(path, out, size_out);
    }
    store::Status truncate_and_sync(const std::string& path, std::uint64_t bytes) override {
        if (!inside(path) || path == root_) return refuse(path);
        return inner_.truncate_and_sync(path, bytes);
    }
    store::Status lock(const std::string& dir, store::LockMode mode, std::unique_ptr<store::FileLock>& out) override {
        if (!inside(dir)) return refuse(dir);
        return inner_.lock(dir, mode, out);
    }
    store::Status adopt_lock(const std::string& dir, int, std::unique_ptr<store::FileLock>&) override {
        return refuse(dir);  // a descriptor from elsewhere is never the importer's
    }

private:
    bool inside(const std::string& path) const { return path_within_root(root_, path); }
    store::Status refuse(const std::string& path) const {
        return store::Status::refused("import: refusing " + path + ", which is outside " + root_);
    }

    store::Fs& inner_;
    std::string root_;
};

// ---- The receipt ----

std::string receipt_text(const ImportReport& rep) {
    std::string out = "nexus-import 1\n";
    for (const auto& [name, tally] : rep.kinds) {
        out += "kind\t" + name + "\t" + std::to_string(tally.count) + "\t" + tally.sha256 + "\n";
    }
    for (const auto& r : rep.v1_reads) {
        out += "read\t" + r.rel_path + "\t" + std::to_string(r.size) + "\t" + r.sha256 + "\n";
    }
    return out;
}

bool valid_kind_name(std::string_view name) {
    if (name.empty()) return false;
    return std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
    });
}

void tell(ImportObserver* obs, std::string_view step, std::string_view kind = {}) {
    if (obs != nullptr) obs->on_step(step, kind);
}

}  // namespace

// ---- V1Source ----

V1Source::~V1Source() {
#if !defined(_WIN32)
    if (root_fd_ >= 0) ::close(root_fd_);
#endif
}

Status V1Source::open(const std::string& v1_dir, std::unique_ptr<V1Source>& out) {
    out.reset();
#if defined(_WIN32)
    (void)v1_dir;
    return Status::Refused("import: not built for Windows");
#else
    std::string canon;
    bool exists = false;
    if (const Status st = canonical_dir(v1_dir, canon, exists); !st.ok()) return st;
    if (!exists) return Status::Refused("import: the v1 directory " + v1_dir + " does not exist");
    const int fd = ::open(canon.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return Status::IoError("import: open " + canon + ": " + errno_text(errno));
    std::unique_ptr<V1Source> src(new V1Source());
    src->root_ = canon;
    src->root_fd_ = fd;
    out = std::move(src);
    return Status::Ok();
#endif
}

Status V1Source::open_parent(std::string_view rel, int& dir_fd, std::string& leaf, bool& exists) const {
    dir_fd = -1;
    exists = false;
#if defined(_WIN32)
    (void)rel;
    (void)leaf;
    return Status::Refused("import: not built for Windows");
#else
    std::vector<std::string> parts;
    if (!split_rel(rel, parts) || parts.empty()) {
        return Status::Refused("import: refusing v1 path \"" + std::string(rel) + "\"");
    }
    leaf = parts.back();
    Fd cur(::fcntl(root_fd_, F_DUPFD_CLOEXEC, 0));
    if (cur.get() < 0) return Status::IoError("import: dup: " + errno_text(errno));
    for (std::size_t i = 0; i + 1 < parts.size(); ++i) {
        const int next = ::openat(cur.get(), parts[i].c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (next < 0) {
            if (errno == ENOENT) return Status::Ok();
            if (errno == ELOOP || errno == ENOTDIR) {
                return Status::Refused("import: v1 path " + std::string(rel) + ": " + parts[i] +
                                       " is not a directory (a symbolic link is never followed)");
            }
            return Status::IoError("import: open " + std::string(rel) + ": " + errno_text(errno));
        }
        Fd replaced(next);
        std::swap(cur, replaced);
    }
    dir_fd = cur.release();
    exists = true;
    return Status::Ok();
#endif
}

Status V1Source::read_file(std::string_view rel, std::string& out, bool& exists) {
    out.clear();
    exists = false;
#if defined(_WIN32)
    (void)rel;
    return Status::Refused("import: not built for Windows");
#else
    int parent_raw = -1;
    std::string leaf;
    bool parent_exists = false;
    if (const Status st = open_parent(rel, parent_raw, leaf, parent_exists); !st.ok()) return st;
    if (!parent_exists) return Status::Ok();
    Fd parent(parent_raw);
    const int raw = ::openat(parent.get(), leaf.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (raw < 0) {
        if (errno == ENOENT) return Status::Ok();
        if (errno == ELOOP) {
            return Status::Refused("import: v1 file " + std::string(rel) + " is a symbolic link; it is not followed");
        }
        return Status::IoError("import: open " + std::string(rel) + ": " + errno_text(errno));
    }
    Fd fd(raw);
    struct stat st{};
    if (::fstat(fd.get(), &st) != 0) return Status::IoError("import: fstat " + std::string(rel) + ": " + errno_text(errno));
    if (!S_ISREG(st.st_mode)) return Status::Refused("import: v1 path " + std::string(rel) + " is not a regular file");
    char chunk[65536];
    for (;;) {
        const ssize_t got = ::read(fd.get(), chunk, sizeof(chunk));
        if (got < 0) {
            if (errno == EINTR) continue;
            return Status::IoError("import: read " + std::string(rel) + ": " + errno_text(errno));
        }
        if (got == 0) break;
        out.append(chunk, static_cast<std::size_t>(got));
    }
    exists = true;
    reads_.push_back(V1ReadRecord{std::string(rel), out.size(), sha256_hex_str(out)});
    return Status::Ok();
#endif
}

Status V1Source::list_dir(std::string_view rel, std::vector<V1DirEntry>& out, bool& exists) {
    out.clear();
    exists = false;
#if defined(_WIN32)
    (void)rel;
    return Status::Refused("import: not built for Windows");
#else
    Fd dir;
    if (rel.empty()) {
        dir = Fd(::openat(root_fd_, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        if (dir.get() < 0) return Status::IoError("import: open v1 directory: " + errno_text(errno));
    } else {
        int parent_raw = -1;
        std::string leaf;
        bool parent_exists = false;
        if (const Status st = open_parent(rel, parent_raw, leaf, parent_exists); !st.ok()) return st;
        if (!parent_exists) return Status::Ok();
        Fd parent(parent_raw);
        const int raw = ::openat(parent.get(), leaf.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (raw < 0) {
            if (errno == ENOENT) return Status::Ok();
            if (errno == ELOOP || errno == ENOTDIR) {
                return Status::Refused("import: v1 path " + std::string(rel) + " is not a directory");
            }
            return Status::IoError("import: open " + std::string(rel) + ": " + errno_text(errno));
        }
        Fd opened(raw);
        std::swap(dir, opened);
    }
    const int listing_fd = ::fcntl(dir.get(), F_DUPFD_CLOEXEC, 0);
    if (listing_fd < 0) return Status::IoError("import: dup: " + errno_text(errno));
    DIR* d = ::fdopendir(listing_fd);
    if (d == nullptr) {
        ::close(listing_fd);
        return Status::IoError("import: fdopendir " + std::string(rel) + ": " + errno_text(errno));
    }
    while (struct dirent* e = ::readdir(d)) {
        if (std::strcmp(e->d_name, ".") == 0 || std::strcmp(e->d_name, "..") == 0) continue;
        struct stat st{};
        V1DirEntry entry;
        entry.name = e->d_name;
        if (::fstatat(dir.get(), e->d_name, &st, AT_SYMLINK_NOFOLLOW) == 0) {
            if (S_ISLNK(st.st_mode)) entry.type = V1DirEntry::Type::Symlink;
            else if (S_ISDIR(st.st_mode)) entry.type = V1DirEntry::Type::Dir;
            else if (S_ISREG(st.st_mode)) entry.type = V1DirEntry::Type::File;
        }
        out.push_back(std::move(entry));
    }
    ::closedir(d);
    std::sort(out.begin(), out.end(), [](const V1DirEntry& a, const V1DirEntry& b) { return a.name < b.name; });
    exists = true;
    return Status::Ok();
#endif
}

// ---- The root guard and the sink ----

bool path_within_root(std::string_view root, std::string_view path) noexcept {
    if (root.empty() || root.front() != '/' || path.empty() || path.front() != '/') return false;
    // Neither may carry a ".", ".." or empty component (a trailing slash included), so the prefix test is exact.
    auto clean = [](std::string_view p) {
        if (p == "/") return true;
        std::size_t start = 1;
        while (start <= p.size()) {
            const std::size_t slash = p.find('/', start);
            const std::size_t end = slash == std::string_view::npos ? p.size() : slash;
            const std::string_view part = p.substr(start, end - start);
            if (part.empty() || part == "." || part == "..") return false;
            if (slash == std::string_view::npos) break;
            start = slash + 1;
        }
        return true;
    };
    if (!clean(root) || !clean(path)) return false;
    if (path == root) return true;
    if (root == "/") return true;
    return path.size() > root.size() && path.substr(0, root.size()) == root && path[root.size()] == '/';
}

std::unique_ptr<store::Fs> make_rooted_fs(store::Fs& inner, std::string root) {
    return std::make_unique<RootedFs>(inner, std::move(root));
}

Status ImportSink::abs_path(std::string_view rel, std::string& out) const {
    std::vector<std::string> parts;
    if (!split_rel(rel, parts) || parts.empty()) {
        return Status::Refused("import: refusing v2 path \"" + std::string(rel) + "\"");
    }
    out = root_;
    for (const auto& p : parts) out += "/" + p;
    return Status::Ok();
}

Status ImportSink::make_dirs(std::string_view rel) {
    std::vector<std::string> parts;
    if (!split_rel(rel, parts) || parts.empty()) {
        return Status::Refused("import: refusing v2 directory \"" + std::string(rel) + "\"");
    }
    std::string path = root_;
    for (const auto& p : parts) {
        path += "/" + p;
        if (const Status st = from_store(fs_.make_dir(path), "import: make " + path); !st.ok()) return st;
    }
    return Status::Ok();
}

Status ImportSink::write_file(std::string_view rel, std::string_view bytes) {
    std::string path;
    if (const Status st = abs_path(rel, path); !st.ok()) return st;
    const store::ByteSpan span{reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()};
    if (const Status st = from_store(fs_.write_new(path, span), "import: write " + path); !st.ok()) return st;
    const std::size_t slash = path.rfind('/');
    return from_store(fs_.sync_dir(path.substr(0, slash)), "import: sync " + path.substr(0, slash));
}

// ---- The state of a directory ----

const char* import_state_tla_name(ImportState s) noexcept {
    switch (s) {
    case ImportState::NotStarted:
        return "empty";
    case ImportState::InProgress:
        return "in_progress";
    case ImportState::Complete:
        return "complete";
    case ImportState::Foreign:
        return "foreign";
    }
    return "unknown";
}

Status import_state_of(store::Fs& fs, const std::string& dir, ImportState& out) {
    out = ImportState::NotStarted;
    std::vector<std::string> names;
    const store::Status listed = fs.list(dir, names);
    if (!listed.is_ok()) {
        if (listed.code() == store::Status::Code::NotFound) return Status::Ok();
        return from_store(listed, "import: list " + dir);
    }
    if (names.empty()) return Status::Ok();
    const bool marker = std::find(names.begin(), names.end(), kImportMarkerName) != names.end();
    const bool receipt = std::find(names.begin(), names.end(), kImportReceiptName) != names.end();
    out = marker ? ImportState::InProgress : (receipt ? ImportState::Complete : ImportState::Foreign);
    return Status::Ok();
}

Status check_state_dir_openable(const std::string& state_dir) {
#if defined(_WIN32)
    (void)state_dir;
    return Status::Ok();
#else
    struct stat st{};
    const std::string marker = state_dir + "/" + kImportMarkerName;
    if (::lstat(marker.c_str(), &st) == 0) {
        return Status::Refused("state directory " + state_dir +
                                   " holds an import that did not finish (" + kImportMarkerName + ")",
                               "remove the directory and run nexus-engine import again");
    }
    if (errno != ENOENT && errno != ENOTDIR) {
        return Status::IoError("state directory " + state_dir + ": cannot check for " + kImportMarkerName + ": " +
                               errno_text(errno));
    }
    return Status::Ok();
#endif
}

// ---- A run ----

Status run_import(const ImportOptions& opts, ImportReport& report) {
    report = ImportReport{};
    tell(opts.observer, "begin");
#if defined(_WIN32)
    return Status::Refused("import: not built for Windows");
#else
    std::vector<std::unique_ptr<ImportKind>> own_kinds;
    std::vector<std::unique_ptr<ImportKind>>* kinds = opts.kinds;
    if (kinds == nullptr) {
        own_kinds = default_import_kinds();
        kinds = &own_kinds;
    }
    {
        std::set<std::string, std::less<>> names;
        for (const auto& k : *kinds) {
            if (!valid_kind_name(k->name()) || !names.insert(std::string(k->name())).second) {
                tell(opts.observer, "refuse");
                return Status::Refused("import: kind name \"" + std::string(k->name()) + "\" is not valid or unique");
            }
        }
    }

    // --from and --to: both canonical, and neither may hold the other.
    std::unique_ptr<V1Source> v1;
    if (const Status st = V1Source::open(opts.from, v1); !st.ok()) {
        tell(opts.observer, "refuse");
        return st;
    }
    std::string to;
    bool to_exists = false;
    if (const Status st = canonical_dir(opts.to, to, to_exists); !st.ok()) {
        tell(opts.observer, "refuse");
        return Status::Refused("import: --to " + opts.to + ": " + st.message);
    }
    if (lexically_within(v1->root(), to) || lexically_within(to, v1->root())) {
        tell(opts.observer, "refuse");
        return Status::Refused("import: --to " + to + " and --from " + v1->root() +
                               " overlap; the v2 state directory must be separate from v1's");
    }
    report.from = v1->root();
    report.to = to;

    std::unique_ptr<store::Fs> os_fs;
    store::Fs* base = opts.v2_fs;
    if (base == nullptr) {
        os_fs = store::make_os_fs();
        base = os_fs.get();
    }
    const std::unique_ptr<store::Fs> rooted = make_rooted_fs(*base, to);

    // Read every kind first: bad v1 data refuses with --to untouched.
    for (auto& k : *kinds) {
        if (const Status st = k->read(*v1); !st.ok()) {
            tell(opts.observer, "refuse");
            return st;
        }
    }

    // --to must be absent or empty; nothing has been written yet.
    ImportState state = ImportState::NotStarted;
    if (to_exists) {
        if (const Status st = import_state_of(*rooted, to, state); !st.ok()) {
            tell(opts.observer, "refuse");
            return st;
        }
    }
    if (state != ImportState::NotStarted) {
        tell(opts.observer, "refuse");
        return Status::Refused("import: --to " + to + " is not empty (" + import_state_tla_name(state) +
                                   "); an import goes into a new directory",
                               "name a directory that does not exist yet");
    }

    // From here every failure leaves the marker: the directory is in progress until the marker goes, last.
    if (!to_exists) {
        if (const Status st = from_store(rooted->make_dir(to), "import: make " + to); !st.ok()) return st;
    }
    ImportSink sink(*rooted, to);
    if (const Status st = sink.write_file(kImportMarkerName, "nexus-import in progress\n"); !st.ok()) return st;
    tell(opts.observer, "start");

    for (auto& k : *kinds) {
        if (const Status st = k->write(*v1, sink); !st.ok()) return st;
        report.kinds.emplace_back(std::string(k->name()), k->tally());
        tell(opts.observer, "write_kind", k->name());
    }
    report.v1_reads = v1->reads();

    if (const Status st = sink.write_file(kImportReceiptName, receipt_text(report)); !st.ok()) return st;
    tell(opts.observer, "seal");
    if (const Status st = from_store(rooted->remove(to + "/" + kImportMarkerName), "import: remove marker"); !st.ok()) {
        return st;
    }
    if (const Status st = from_store(rooted->sync_dir(to), "import: sync " + to); !st.ok()) return st;
    tell(opts.observer, "unmark");
    return Status::Ok();
#endif
}

}  // namespace nexus::app::migration
