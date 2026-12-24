// nexus application, layer A7: the files board notes carry (board_files.h).
#include "app/broker/board_files.h"

#include <array>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <vector>

#include "core/crypto/pq_sign.h"
#include "core/platform/platform.h"

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::broker {
namespace {

namespace fs = std::filesystem;

bool sync_dir(const std::string& dir) {
#if defined(_WIN32)
    (void)dir;  // NTFS journals a name with its file's flush
    return true;
#else
    const int fd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return false;
    const bool ok = ::fsync(fd) == 0;
    ::close(fd);
    return ok;
#endif
}

bool make_private_dir(const std::string& dir, bool& made) {
    std::error_code ec;
    made = fs::create_directory(dir, ec);
    if (ec) return false;
#if !defined(_WIN32)
    if (made && ::chmod(dir.c_str(), 0700) != 0) return false;
#endif
    return true;
}

bool plain(const std::string& part) {
    if (part.empty() || part == "." || part == "..") return false;
    for (const unsigned char c : part)
        if (c < 32 || c == 127 || c == '/' || c == '\\') return false;
    return true;
}

std::string dir_of(const std::string& place) { return place.substr(0, place.find('/')); }

std::string file_sha256(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    ::nexus::core::crypto::Sha256Stream sha;
    std::vector<char> buf(64u * 1024u);
    while (in.read(buf.data(), static_cast<std::streamsize>(buf.size())) || in.gcount() > 0)
        sha.update(std::string_view(buf.data(), static_cast<std::size_t>(in.gcount())));
    return in.bad() ? std::string() : sha.finish_hex();
}

}  // namespace

bool BoardFiles::place_ok(const std::string& place) {
    const std::size_t sep = place.find('/');
    return sep != std::string::npos && plain(place.substr(0, sep)) && plain(place.substr(sep + 1));
}

std::shared_ptr<BoardFiles> BoardFiles::open(const std::string& root, std::string& why) {
    const fs::path path(root);
    bool made = false;
    if (!make_private_dir(path.parent_path().string(), made) || !make_private_dir(root, made) ||
        (made && (!sync_dir(path.parent_path().string()) || !sync_dir(path.parent_path().parent_path().string())))) {
        why = "the board's file directory " + root + " cannot be made";
        return nullptr;
    }
    return std::shared_ptr<BoardFiles>(new BoardFiles(root));
}

std::unique_ptr<BoardFiles::Stage> BoardFiles::stage(std::string& why) const {
    std::array<unsigned char, 16> random{};
    if (!::nexus::core::platform::random_bytes(random.data(), random.size()).ok()) {
        why = "no random name could be drawn";
        return nullptr;
    }
    std::string dir = "f-";
    for (const unsigned char b : random) {
        dir += "0123456789abcdef"[b >> 4];
        dir += "0123456789abcdef"[b & 15];
    }
    bool made = false;
    if (!make_private_dir(root_ + "/" + dir, made) || !made) {
        why = "the board's file directory cannot be written";
        return nullptr;
    }
    return std::unique_ptr<Stage>(new Stage(shared_from_this(), dir));
}

BoardFiles::Stage::~Stage() {
    if (!kept_) store_->doom(place("x"));
}

bool BoardFiles::Stage::add(const std::string& root, const std::string& rel, const std::string& name,
                            std::uint64_t max_bytes, const std::atomic<bool>& cancel, ConfinedCopy& out) {
    return confined_copy_new(root, rel, max_bytes, store_->root_, place(name), {}, cancel, out);
}

bool BoardFiles::Stage::sync() { return sync_dir(store_->root_ + "/" + dir_) && sync_dir(store_->root_); }

bool BoardFiles::copy_out(const std::string& place, const std::string& sha256, const std::string& to_root,
                          const std::string& to_rel, const std::atomic<bool>& cancel, ConfinedCopy& out) const {
    out = ConfinedCopy{};
    if (!place_ok(place)) {
        out.from_source = true;
        out.why = "its record is unreadable";
        return false;
    }
    if (confined_copy_new(root_, place, UINT64_MAX, to_root, to_rel, sha256, cancel, out)) return true;
    if (out.from_source && out.why == "no such file") out.why = "the board no longer holds it";
    return false;
}

void BoardFiles::drop(const std::string& place) const {
    std::error_code ec;
    if (place_ok(place)) fs::remove_all(root_ + "/" + dir_of(place), ec);
}

void BoardFiles::doom(const std::string& place) const {
    const std::lock_guard<std::mutex> lock(mu_);
    doomed_.push_back(place);
}

bool BoardFiles::has_doomed() const {
    const std::lock_guard<std::mutex> lock(mu_);
    return !doomed_.empty();
}

void BoardFiles::remove_doomed() const {
    std::vector<std::string> now;
    {
        const std::lock_guard<std::mutex> lock(mu_);
        now.swap(doomed_);
    }
    for (const std::string& place : now) drop(place);
}

bool BoardFiles::put(const std::string& place, const std::string& bytes, const std::string& sha256,
                     std::string& why) const {
    if (!place_ok(place)) return why = "its record is unreadable", false;
    const std::string path = root_ + "/" + place, dir = root_ + "/" + dir_of(place);
    bool made = false;
    if (!make_private_dir(dir, made)) return why = "its directory cannot be made", false;
    std::error_code ec;
    if (fs::exists(path, ec)) {
        if (file_sha256(path) == sha256) return sync_dir(dir) && sync_dir(root_);
        fs::remove(path, ec);  // cut short by an earlier start
    }
    bool exists = false;
    return confined_create_new(root_, place, bytes, exists, why) && sync_dir(dir) && sync_dir(root_);
}

std::size_t BoardFiles::sweep(const std::set<std::string>& places) const {
    std::set<std::string> keep;
    for (const std::string& p : places) keep.insert(dir_of(p));
    std::vector<fs::path> gone;
    std::error_code ec;
    for (fs::directory_iterator it(root_, ec), end; !ec && it != end; it.increment(ec))
        if (keep.count(it->path().filename().string()) == 0) gone.push_back(it->path());
    std::size_t n = 0;
    for (const fs::path& p : gone) {
        fs::remove_all(p, ec);
        if (!ec) ++n;
    }
    return n;
}

}  // namespace nexus::app::broker
