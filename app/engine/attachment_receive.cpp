#include "app/engine/attachment_receive.h"

#include "core/platform/platform.h"

#include <cerrno>
#include <cstring>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::engine {
namespace {

AttachmentPlacement refuse(std::string code, std::string detail = {}) {
    AttachmentPlacement p;
    p.refusal = std::move(code);
    p.detail = std::move(detail);
    return p;
}

std::string random_folder_name() {
    std::uint8_t raw[12] = {};
    if (!core::platform::random_bytes(raw, sizeof(raw)).ok()) return {};
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(24);
    for (const std::uint8_t b : raw) {
        out.push_back(kHex[b >> 4]);
        out.push_back(kHex[b & 0x0f]);
    }
    return out;
}

bool folder_name_ok(const std::string& name) {
    if (name.size() != 24) return false;
    for (const char c : name) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

}  // namespace

bool attachment_name_ok(std::string_view name) {
    if (name.empty() || name == "." || name == ".." || name.size() > kMaxAttachmentNameBytes) return false;
    for (const char c : name) {
        const auto u = static_cast<unsigned char>(c);
        if (u < 32 || u == 127 || c == '/' || c == '\\') return false;
    }
    return true;
}

#if defined(_WIN32)

AttachmentPlacement place_attachment(const AttachmentTarget&, std::string_view name,
                                     const std::vector<std::uint8_t>& bytes) {
    // v1's receiver never ran on a Windows server.
    if (!attachment_name_ok(name)) return refuse("bad-name");
    if (bytes.size() > kMaxAttachmentBytes) return refuse("too-large");
    return refuse("unsupported-here");
}

#else

namespace {

class Fd {
public:
    explicit Fd(int fd = -1) : fd_(fd) {}
    ~Fd() { reset(); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    int get() const { return fd_; }
    void reset(int fd = -1) {
        if (fd_ >= 0) ::close(fd_);
        fd_ = fd;
    }

private:
    int fd_;
};

std::string os_error(int err) { return std::strerror(err); }

bool sync_fd(const AttachmentTarget& target, int fd) {
    if (::fsync(fd) != 0) return false;
    if (target.on_sync) {
        struct stat st{};
        if (::fstat(fd, &st) == 0) {
            target.on_sync(static_cast<std::uint64_t>(st.st_dev), static_cast<std::uint64_t>(st.st_ino));
        }
    }
    return true;
}

}  // namespace

AttachmentPlacement place_attachment(const AttachmentTarget& target, std::string_view name,
                                     const std::vector<std::uint8_t>& bytes) {
    if (!attachment_name_ok(name)) return refuse("bad-name");
    if (bytes.size() > kMaxAttachmentBytes) return refuse("too-large");
    const std::string& working = target.working_dir;
    if (working.empty() || working[0] != '/') return refuse("workspace-not-absolute");

    // The parts of the working directory, as Python's Path gives them: empty and `.` parts fold away, `..` is
    // refused (v1: `".." in working.parts`).
    std::vector<std::string> parts;
    for (std::size_t at = 1; at <= working.size();) {
        const std::size_t slash = working.find('/', at);
        const std::size_t end = slash == std::string::npos ? working.size() : slash;
        std::string part = working.substr(at, end - at);
        if (part == "..") return refuse("workspace-not-absolute");
        if (!part.empty() && part != ".") parts.push_back(std::move(part));
        at = end + 1;
    }

    // Held by descriptor from `/`: the AI may rename folders while the file arrives.
    const int dir_flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
    Fd root(::open("/", dir_flags));
    if (root.get() < 0) return refuse("no-workspace", os_error(errno));
    for (const std::string& part : parts) {
        const int child = ::openat(root.get(), part.c_str(), dir_flags);
        if (child < 0) return refuse("no-workspace", os_error(errno));
        root.reset(child);
    }
    if (target.before_write) target.before_write();

    if (::mkdirat(root.get(), "incoming", 0700) == 0) {
        // The new incoming/ named durably in the working directory.
        if (!sync_fd(target, root.get())) return refuse("unwritable", os_error(errno));
    } else if (errno != EEXIST) {
        return refuse("unwritable", os_error(errno));
    }
    Fd incoming(::openat(root.get(), "incoming", dir_flags));
    if (incoming.get() < 0) return refuse("unwritable", os_error(errno));
    root.reset();

    const std::string folder = target.folder_name ? target.folder_name() : random_folder_name();
    if (!folder_name_ok(folder)) return refuse("unwritable", "no random folder name");
    if (::mkdirat(incoming.get(), folder.c_str(), 0700) != 0) return refuse("unwritable", os_error(errno));
    Fd dest(::openat(incoming.get(), folder.c_str(), dir_flags));
    if (dest.get() < 0) {
        const int err = errno;
        (void)::unlinkat(incoming.get(), folder.c_str(), AT_REMOVEDIR);
        return refuse("unwritable", os_error(err));
    }

    const std::string temp = ".upload-" + (target.folder_name ? target.folder_name() : random_folder_name());
    const std::string file_name(name);
    auto fail = [&](int err) {
        (void)::unlinkat(dest.get(), temp.c_str(), 0);
        (void)::unlinkat(incoming.get(), folder.c_str(), AT_REMOVEDIR);
        return refuse("unwritable", os_error(err));
    };
    if (temp.size() != 8 + 24) return fail(EIO);
    {
        Fd out(::openat(dest.get(), temp.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_NOFOLLOW | O_CLOEXEC, 0600));
        if (out.get() < 0) {
            const int err = errno;
            (void)::unlinkat(incoming.get(), folder.c_str(), AT_REMOVEDIR);
            return refuse("unwritable", os_error(err));
        }
        std::size_t done = 0;
        while (done < bytes.size()) {
            const ssize_t n = ::write(out.get(), bytes.data() + done, bytes.size() - done);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return fail(n < 0 ? errno : EIO);
            done += static_cast<std::size_t>(n);
        }
        if (!sync_fd(target, out.get())) return fail(errno);
    }
    if (::renameat(dest.get(), temp.c_str(), dest.get(), file_name.c_str()) != 0) return fail(errno);
    // The path is answered only once it survives a power loss: the file's name in its folder, and the folder's in
    // incoming/, each synced.
    if (!sync_fd(target, dest.get()) || !sync_fd(target, incoming.get())) {
        const int err = errno;
        (void)::unlinkat(dest.get(), file_name.c_str(), 0);
        (void)::unlinkat(incoming.get(), folder.c_str(), AT_REMOVEDIR);
        return refuse("unwritable", os_error(err));
    }
    AttachmentPlacement placed;
    placed.ok = true;
    placed.path = "incoming/" + folder + "/" + file_name;
    return placed;
}

#endif

}  // namespace nexus::app::engine
