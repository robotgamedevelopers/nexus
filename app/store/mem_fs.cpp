#include "fs.h"

#include <algorithm>
#include <string_view>

namespace nexus::app::store {

std::string dir_of(const std::string& path) {
    const std::size_t slash = path.rfind('/');
    return slash == std::string::npos ? std::string(".") : path.substr(0, slash);
}

std::string name_of(const std::string& path) {
    const std::size_t slash = path.rfind('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::uint64_t Rng::next() {
    std::uint64_t z = (s_ += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

class MemAppendFile : public AppendFile {
public:
    MemAppendFile(MemFs* fs, std::string path, int inode)
        : fs_(fs), path_(std::move(path)), inode_(inode) {}

    Status size(std::uint64_t& bytes) const override {
        if (fs_->resolve_live_inode(path_) != inode_) {
            return Status::refused("journal log " + path_ + " was removed or replaced; restore it and reopen");
        }
        bytes = fs_->inodes_.at(inode_).live.size();
        return Status::ok();
    }

    Status append(ByteSpan data) override {
        Status s = fs_->step("write", path_);
        if (!s.is_ok()) {
            return s;
        }
        auto it = fs_->inodes_.find(inode_);
        if (it == fs_->inodes_.end()) {
            return Status::not_found("memfs append: inode missing for " + path_);
        }
        it->second.live.insert(it->second.live.end(), data.begin(), data.end());
        it->second.sync_pending = true;
        return Status::ok();
    }

    Status sync() override {
        Status s = fs_->step("sync", path_);
        if (!s.is_ok()) {
            return s;
        }
        auto it = fs_->inodes_.find(inode_);
        if (it == fs_->inodes_.end()) {
            return Status::not_found("memfs sync: inode missing for " + path_);
        }
        it->second.durable = it->second.live;
        it->second.sync_pending = false;
        return Status::ok();
    }

private:
    MemFs* fs_;
    std::string path_;
    int inode_;
};

class MemLock : public FileLock {
public:
    MemLock(MemFs* fs, std::string dir, LockMode mode)
        : fs_(fs), dir_(std::move(dir)), mode_(mode), held_(true) {}

    ~MemLock() override { release(); }

    Status alive() const override {
        auto it = fs_->dirs_.find(dir_);
        if (it == fs_->dirs_.end() || it->second.unlinked) {
            return Status::failed("store " + dir_ + ": directory was removed while held");
        }
        return Status::ok();
    }

    void abandon_for_test() override { release(); }

private:
    void release() {
        if (!held_) {
            return;
        }
        held_ = false;
        auto it = fs_->dirs_.find(dir_);
        if (it == fs_->dirs_.end()) {
            return;
        }
        if (mode_ == LockMode::Exclusive) {
            it->second.exclusive_holders = std::max(0, it->second.exclusive_holders - 1);
        } else {
            it->second.shared_holders = std::max(0, it->second.shared_holders - 1);
        }
    }

    MemFs* fs_;
    std::string dir_;
    LockMode mode_;
    bool held_;
};

Status MemFs::step(const char* what, const std::string& path) {
    if (dead_) {
        return Status::failed(std::string("memfs: ") + what + " " + path + " after an injected crash");
    }
    ++calls_;
    if (fail_write_ > 0 && std::string_view(what) == "write") {
        --fail_write_;
        return Status::failed(std::string("memfs: injected write I/O error on ") + path);
    }
    if (fail_sync_ > 0 && std::string_view(what) == "sync") {
        --fail_sync_;
        return Status::failed(std::string("memfs: injected sync I/O error on ") + path);
    }
    if (fail_sync_at_ != 0 && calls_ == fail_sync_at_ && std::string_view(what) == "sync") {
        fail_sync_at_ = 0;
        return Status::failed(std::string("memfs: injected sync I/O error on ") + path);
    }
    if (fails_ && fails_(what, path)) {
        return Status::failed(std::string("memfs: injected ") + what + " error on " + path);
    }
    if (fail_truncate_ && std::string_view(what) == "truncate") {
        fail_truncate_ = false;
        return Status::failed(std::string("memfs: injected truncate I/O error on ") + path);
    }
    if (on_step_) {
        on_step_(what, path);
    }
    return Status::ok();
}

int MemFs::new_inode(Bytes initial_live, Bytes initial_dur, bool pending) {
    const int id = next_inode_++;
    inodes_[id] = Inode{std::move(initial_live), std::move(initial_dur), pending};
    return id;
}

int MemFs::resolve_live_inode(const std::string& path) const {
    auto dit = dirs_.find(dir_of(path));
    if (dit == dirs_.end() || dit->second.unlinked) {
        return 0;
    }
    auto fit = dit->second.live_entries.find(name_of(path));
    return fit == dit->second.live_entries.end() ? 0 : fit->second;
}

Status MemFs::make_dir(const std::string& dir) {
    Status s = step("mkdir", dir);
    if (!s.is_ok()) {
        return s;
    }
    auto it = dirs_.find(dir);
    if (it == dirs_.end()) {
        dirs_.emplace(dir, DirState{});
    } else if (it->second.unlinked) {
        it->second = DirState{};
    }
    return Status::ok();
}

Status MemFs::list(const std::string& dir, std::vector<std::string>& names) {
    names.clear();
    Status s = step("list", dir);
    if (!s.is_ok()) {
        return s;
    }
    auto it = dirs_.find(dir);
    if (it == dirs_.end() || it->second.unlinked) {
        return Status::not_found("directory does not exist: " + dir);
    }
    for (const auto& [name, ino] : it->second.live_entries) {
        (void)ino;
        names.push_back(name);
    }
    return Status::ok();
}

Status MemFs::read_whole(const std::string& path, Bytes& out) {
    out.clear();
    Status s = step("read", path);
    if (!s.is_ok()) {
        return s;
    }
    const int ino = resolve_live_inode(path);
    if (ino == 0) {
        return Status::not_found("missing file: " + path);
    }
    out = inodes_.at(ino).live;
    return Status::ok();
}

Status MemFs::write_new(const std::string& path, ByteSpan data) {
    if (fail_half_ && !dead_) {
        fail_half_ = false;
        const auto dir = dirs_.find(dir_of(path));
        if (dir != dirs_.end() && !dir->second.unlinked) {
            const Bytes half(data.begin(), data.begin() + static_cast<std::ptrdiff_t>(data.size() / 2));
            const int ino = new_inode(half, half, false);
            dir->second.live_entries[name_of(path)] = ino;
            pending_ops_.push_back(DirOp{dir_of(path), {}, name_of(path), ino});
        }
        return Status::failed("memfs: no space left for " + path);
    }
    Status s = step("write", path);
    if (!s.is_ok()) {
        return s;
    }
    const std::string d = dir_of(path);
    const std::string n = name_of(path);
    auto dit = dirs_.find(d);
    if (dit == dirs_.end() || dit->second.unlinked) {
        return Status::not_found("missing directory: " + d);
    }
    Bytes copy(data.begin(), data.end());
    const int ino = new_inode(copy, {}, true);
    dit->second.live_entries[n] = ino;
    pending_ops_.push_back(DirOp{d, {}, n, ino});
    Status sy = step("sync", path);
    if (!sy.is_ok()) {
        return sy;
    }
    inodes_[ino].durable = inodes_[ino].live;
    inodes_[ino].sync_pending = false;
    return Status::ok();
}

Status MemFs::rename(const std::string& from, const std::string& to) {
    Status s = step("rename", from + " -> " + to);
    if (!s.is_ok()) {
        return s;
    }
    const std::string fd = dir_of(from);
    const std::string td = dir_of(to);
    if (fd != td) {
        return Status::refused("cross-directory rename not supported: " + from);
    }
    auto dit = dirs_.find(fd);
    if (dit == dirs_.end() || dit->second.unlinked) {
        return Status::not_found("missing directory: " + fd);
    }
    const std::string fn = name_of(from);
    const std::string tn = name_of(to);
    auto fit = dit->second.live_entries.find(fn);
    if (fit == dit->second.live_entries.end()) {
        return Status::not_found("missing rename source: " + from);
    }
    const int ino = fit->second;
    dit->second.live_entries.erase(fit);
    dit->second.live_entries[tn] = ino;
    pending_ops_.push_back(DirOp{fd, fn, tn, ino});
    return Status::ok();
}

Status MemFs::remove(const std::string& path) {
    Status s = step("remove", path);
    if (!s.is_ok()) {
        return s;
    }
    const std::string d = dir_of(path);
    auto dit = dirs_.find(d);
    if (dit == dirs_.end() || dit->second.unlinked) {
        return Status::not_found("missing directory: " + d);
    }
    const std::string n = name_of(path);
    auto fit = dit->second.live_entries.find(n);
    if (fit == dit->second.live_entries.end()) {
        return Status::not_found("missing file: " + path);
    }
    dit->second.live_entries.erase(fit);
    pending_ops_.push_back(DirOp{d, n, {}, 0});
    return Status::ok();
}

Status MemFs::sync_dir(const std::string& dir) {
    Status s = step("syncdir", dir);
    if (!s.is_ok()) {
        return s;
    }
    auto dit = dirs_.find(dir);
    if (dit == dirs_.end()) {
        // The directory a made one is in: this disk has no names of directories to lose.
        for (const auto& [name, state] : dirs_) {
            if (name.size() > dir.size() + 1 && name.compare(0, dir.size() + 1, dir + "/") == 0) return Status::ok();
        }
    }
    if (dit == dirs_.end() || dit->second.unlinked) {
        return Status::not_found("missing directory: " + dir);
    }
    dit->second.durable_entries = dit->second.live_entries;
    pending_ops_.erase(
        std::remove_if(pending_ops_.begin(), pending_ops_.end(),
                       [&](const DirOp& op) { return op.dir == dir; }),
        pending_ops_.end());
    return Status::ok();
}

Status MemFs::open_append(const std::string& path, std::unique_ptr<AppendFile>& out, std::uint64_t* size_out) {
    out.reset();
    Status s = step("open_append", path);
    if (!s.is_ok()) {
        return s;
    }
    const std::string d = dir_of(path);
    auto dit = dirs_.find(d);
    if (dit == dirs_.end() || dit->second.unlinked) {
        return Status::not_found("missing directory: " + d);
    }
    const std::string n = name_of(path);
    int ino = 0;
    auto fit = dit->second.live_entries.find(n);
    if (fit == dit->second.live_entries.end()) {
        ino = new_inode({}, {}, false);
        dit->second.live_entries[n] = ino;
        pending_ops_.push_back(DirOp{d, {}, n, ino});
        // Wait: ensure newly created empty log file name is synced like open_append create when synced.
    } else {
        ino = fit->second;
    }
    if (size_out != nullptr) {
        *size_out = static_cast<std::uint64_t>(inodes_[ino].live.size());
    }
    out = std::make_unique<MemAppendFile>(this, path, ino);
    return Status::ok();
}

Status MemFs::truncate_and_sync(const std::string& path, std::uint64_t bytes) {
    Status s = step("truncate", path);
    if (!s.is_ok()) {
        return s;
    }
    const int ino = resolve_live_inode(path);
    if (ino == 0) {
        return Status::not_found("missing file: " + path);
    }
    Inode& node = inodes_.at(ino);
    if (bytes < node.live.size()) {
        node.live.resize(static_cast<std::size_t>(bytes));
    }
    Status sy = step("sync", path);
    if (!sy.is_ok()) {
        return sy;
    }
    node.durable = node.live;
    node.sync_pending = false;
    return Status::ok();
}

Status MemFs::lock(const std::string& dir, LockMode mode, std::unique_ptr<FileLock>& out) {
    out.reset();
    if (unlockable_) {
        return Status::failed(dir + " is on an unlockable network filesystem");
    }
    auto it = dirs_.find(dir);
    if (it == dirs_.end() || it->second.unlinked) {
        return Status::not_found("missing directory: " + dir);
    }
    if (mode == LockMode::Exclusive) {
        if (it->second.exclusive_holders > 0) {
            return Status::busy(dir + " is locked by a writer");
        }
        if (it->second.shared_holders > 0) {
            return Status::busy(dir + " is held by readers");
        }
        ++it->second.exclusive_holders;
    } else {
        if (it->second.exclusive_holders > 0) {
            return Status::busy(dir + " is locked by a writer");
        }
        ++it->second.shared_holders;
    }
    out = std::make_unique<MemLock>(this, dir, mode);
    return Status::ok();
}

Status MemFs::adopt_lock(const std::string& dir, int, std::unique_ptr<FileLock>& out) {
    return lock(dir, LockMode::Exclusive, out);
}

void MemFs::crash(const CrashPlan& plan) {
    dead_ = false;
    fail_write_ = 0;
    fail_half_ = false;
    fail_sync_ = 0;
    fail_sync_at_ = 0;
    fails_ = {};
    fail_truncate_ = false;

    // Replay chosen subset of pending directory operations over durable_entries.
    for (auto& [dname, dir] : dirs_) {
        dir.exclusive_holders = 0;
        dir.shared_holders = 0;
        std::map<std::string, int> rebuilt = dir.durable_entries;
        for (std::size_t i = 0; i < pending_ops_.size(); ++i) {
            if (pending_ops_[i].dir != dname) {
                continue;
            }
            const bool keep = i < plan.keep_dir_ops.size() && plan.keep_dir_ops[i];
            if (!keep) {
                continue;
            }
            if (!pending_ops_[i].from.empty()) {
                rebuilt.erase(pending_ops_[i].from);
            }
            if (!pending_ops_[i].to.empty()) {
                rebuilt[pending_ops_[i].to] = pending_ops_[i].inode;
            }
        }
        dir.durable_entries = rebuilt;
        dir.live_entries = std::move(rebuilt);
    }
    pending_ops_.clear();

    // Resolve pending byte writes on each inode.
    for (auto& [id, node] : inodes_) {
        (void)id;
        if (!node.sync_pending && node.live == node.durable) {
            continue;
        }
        if (plan.tail_fate == TailFate::Revert) {
            node.live = node.durable;
        } else {
            const std::size_t dur_sz = node.durable.size();
            const std::size_t extra = node.live.size() > dur_sz
                ? static_cast<std::size_t>(std::min<std::uint64_t>(node.live.size() - dur_sz, plan.keep_unsynced_bytes))
                : 0;
            node.live.resize(dur_sz + extra);
            if (plan.tail_fate == TailFate::CorruptTornTail && extra > 0) {
                const std::size_t off = dur_sz + static_cast<std::size_t>(
                    std::min<std::uint64_t>(plan.corrupt_offset_from_durable, extra - 1));
                node.live[off] ^= 0xA5u;
            }
            node.durable = node.live;
        }
        node.sync_pending = false;
    }
}

void MemFs::corrupt_durable(const std::string& path, std::uint64_t offset, std::uint8_t xor_mask) {
    const int ino = resolve_live_inode(path);
    if (ino == 0) {
        return;
    }
    Inode& node = inodes_.at(ino);
    if (offset < node.durable.size()) {
        node.durable[static_cast<std::size_t>(offset)] ^= xor_mask;
    }
    if (offset < node.live.size()) {
        node.live[static_cast<std::size_t>(offset)] ^= xor_mask;
    }
}

void MemFs::mark_dir_removed(const std::string& dir) {
    auto it = dirs_.find(dir);
    if (it != dirs_.end()) {
        it->second.unlinked = true;
    }
}

void MemFs::clear_faults() {
    dead_ = false;
    unlockable_ = false;
    fail_write_ = 0;
    fail_sync_ = 0;
    fail_sync_at_ = 0;
    fails_ = {};
    fail_truncate_ = false;
}

std::uint64_t MemFs::durable_size(const std::string& path) const {
    auto dit = dirs_.find(dir_of(path));
    if (dit == dirs_.end() || dit->second.unlinked) {
        return 0;
    }
    auto fit = dit->second.durable_entries.find(name_of(path));
    if (fit == dit->second.durable_entries.end()) {
        return 0;
    }
    return static_cast<std::uint64_t>(inodes_.at(fit->second).durable.size());
}

bool MemFs::is_locked_exclusive(const std::string& dir) const {
    auto dit = dirs_.find(dir);
    return dit != dirs_.end() && !dit->second.unlinked && dit->second.exclusive_holders > 0;
}

} // namespace nexus::app::store
