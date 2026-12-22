// File system shims for the importer's tests and walk: a recorder of every operation, and a fault that fails the
// n-th write (an import cut off part way). Both forward to a real file system.
#pragma once

#include "../../store/fs.h"

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace nexus::app::migration::testing {

class ShimFs : public store::Fs {
public:
    explicit ShimFs(store::Fs& inner) : inner_(inner) {}

    store::Status make_dir(const std::string& dir) override {
        if (auto st = before("make_dir", dir, true); !st.is_ok()) return st;
        return inner_.make_dir(dir);
    }
    store::Status list(const std::string& dir, std::vector<std::string>& names) override {
        if (auto st = before("list", dir, false); !st.is_ok()) return st;
        return inner_.list(dir, names);
    }
    store::Status read_whole(const std::string& path, store::Bytes& out) override {
        if (auto st = before("read_whole", path, false); !st.is_ok()) return st;
        return inner_.read_whole(path, out);
    }
    store::Status write_new(const std::string& path, store::ByteSpan data) override {
        if (auto st = before("write_new", path, true); !st.is_ok()) return st;
        return inner_.write_new(path, data);
    }
    store::Status sync_with_new_file(store::AppendFile& append, const std::string& path,
                                     store::ByteSpan data) override {
        if (auto st = before("sync_with_new_file", path, true); !st.is_ok()) return st;
        return inner_.sync_with_new_file(append, path, data);
    }
    store::Status rename(const std::string& from, const std::string& to) override {
        if (auto st = before("rename_from", from, true); !st.is_ok()) return st;
        if (auto st = before("rename_to", to, true); !st.is_ok()) return st;
        return inner_.rename(from, to);
    }
    store::Status remove(const std::string& path) override {
        if (auto st = before("remove", path, true); !st.is_ok()) return st;
        return inner_.remove(path);
    }
    store::Status sync_dir(const std::string& dir) override {
        if (auto st = before("sync_dir", dir, false); !st.is_ok()) return st;
        return inner_.sync_dir(dir);
    }
    store::Status open_append(const std::string& path, std::unique_ptr<store::AppendFile>& out,
                              std::uint64_t* size_out) override {
        if (auto st = before("open_append", path, true); !st.is_ok()) return st;
        return inner_.open_append(path, out, size_out);
    }
    store::Status truncate_and_sync(const std::string& path, std::uint64_t bytes) override {
        if (auto st = before("truncate_and_sync", path, true); !st.is_ok()) return st;
        return inner_.truncate_and_sync(path, bytes);
    }
    store::Status lock(const std::string& dir, store::LockMode mode, std::unique_ptr<store::FileLock>& out) override {
        if (auto st = before("lock", dir, true); !st.is_ok()) return st;
        return inner_.lock(dir, mode, out);
    }
    store::Status adopt_lock(const std::string& dir, int descriptor, std::unique_ptr<store::FileLock>& out) override {
        if (auto st = before("adopt_lock", dir, true); !st.is_ok()) return st;
        return inner_.adopt_lock(dir, descriptor, out);
    }

protected:
    virtual store::Status before(const char* op, const std::string& path, bool mutating) = 0;
    store::Fs& inner() { return inner_; }

private:
    store::Fs& inner_;
};

// Records every operation that reaches it, with its path and whether it changes anything.
class RecordingFs final : public ShimFs {
public:
    struct Op {
        std::string op;
        std::string path;
        bool mutating = false;
    };
    using ShimFs::ShimFs;
    std::vector<Op> ops;

protected:
    store::Status before(const char* op, const std::string& path, bool mutating) override {
        ops.push_back(Op{op, path, mutating});
        return store::Status::ok();
    }
};

// Fails the n-th changing operation (1-based) and every one after it, as a run cut off at that point would never
// make them. n = 0 never fails. `failed` says whether it did.
class FaultFs final : public ShimFs {
public:
    FaultFs(store::Fs& inner, std::uint64_t fail_at) : ShimFs(inner), fail_at_(fail_at) {}
    std::uint64_t mutating_seen = 0;
    bool failed = false;

protected:
    store::Status before(const char*, const std::string& path, bool mutating) override {
        if (!mutating) return failed ? store::Status::failed("cut off: " + path) : store::Status::ok();
        ++mutating_seen;
        if (fail_at_ != 0 && mutating_seen >= fail_at_) {
            failed = true;
            return store::Status::failed("cut off: " + path);
        }
        return store::Status::ok();
    }

private:
    std::uint64_t fail_at_;
};

}  // namespace nexus::app::migration::testing
