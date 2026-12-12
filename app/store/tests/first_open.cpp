// Drop the new store's directory entry on power loss unless its parent was flushed.
// MemFs already models the durability of the log name and its contents separately.
#include "store.h"

#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

using namespace nexus::app::store;

namespace {
constexpr const char* root = "base";
constexpr const char* dir = "base/store";

class FirstOpenFs final : public MemFs {
public:
    bool fail_parent = false;
    bool skip_parent = false;
    bool published = false;

    Status sync_dir(const std::string& path) override {
        if (path != root) return MemFs::sync_dir(path);
        if (fail_parent) return Status::failed("parent flush failed");
        if (skip_parent) return Status::ok();
        Status st = MemFs::sync_dir(path);
        published = st.is_ok();
        return st;
    }
};

bool put_first(Store& s) {
    return s.transact([](Transaction& tx) { return tx.put("cards", "one", Bytes{42}); }).is_ok();
}

bool check_parents() {
    if (store_parent("store") != "." || store_parent("/store") != "/" ||
        store_parent("base/store/") != "base") return false;
#ifdef _WIN32
    if (store_parent(R"(C:\store)") != R"(C:\)" ||
        store_parent(R"(C:\base\store\)") != R"(C:\base)") return false;
#endif
    return true;
}

// A process exit can leave a complete batch in cache. A second power loss
// after writable reopen must preserve the exact value that reopen exposed.
bool check_replay(std::ostream* out, bool skip_sync) {
    MemFs fs;
    std::unique_ptr<Store> s;
    OpenOptions unsynced;
    unsynced.journal_fault = Journal::Fault::NoSync;
    if (!Store::open(fs, dir, unsynced, s).is_ok() || !put_first(*s)) return false;
    s.reset();
    if (fs.durable_size("base/store/log") != 0) return false;
    if (!Store::open(fs, dir, skip_sync ? unsynced : OpenOptions{}, s).is_ok()) return false;
    const auto visible = s->get("cards", "one");
    if (s->seq() != 1 || !visible || visible->value != Bytes{42}) return false;
    if (out) *out << "Served == " << s->seq() << "\n";
    s.reset();
    fs.clean_reboot();
    if (!Store::open(fs, dir, {}, s).is_ok()) return false;
    const auto restored = s->get("cards", "one");
    if (s->seq() && (!restored || restored->value != visible->value)) return false;
    // In trace mode leave the verdict to ReplayDurable, including its witness.
    if (out) *out << "AfterPowerLoss == " << s->seq() << "\n";
    return out != nullptr || s->seq() == 1;
}

bool check_retry() {
    FirstOpenFs fs;
    std::unique_ptr<Store> s;
    if (!fs.make_dir(root).is_ok()) return false;
    fs.fail_parent = true;
    Status st = Store::open(fs, dir, {}, s);
    if (st.message() != "parent flush failed" || s || fs.is_locked_exclusive(dir)) return false;
    // mkdir now sees an existing directory. It still needs its first parent flush.
    fs.fail_parent = false;
    if (!Store::open(fs, dir, {}, s).is_ok() || !fs.published || !put_first(*s)) return false;
    s.reset();
    fs.clean_reboot();
    // A log left by an earlier build need not imply a durable parent.
    fs.fail_parent = true;
    OpenOptions ro;
    ro.read_only = true;
    if (!Store::open(fs, dir, ro, s).is_ok() || s->seq() != 1) return false;
    s.reset();
    st = Store::open(fs, dir, {}, s);
    if (st.message() != "parent flush failed" || s || fs.is_locked_exclusive(dir)) return false;
    fs.fail_parent = false;
    return Store::open(fs, dir, {}, s).is_ok() && s->seq() == 1;
}
} // namespace

int main(int argc, char** argv) {
    // Optional CMake walk interface: SEED STEPS OUT [--faulty-parent|--faulty-replay].
    const bool trace = argc == 4 || argc == 5;
    FirstOpenFs fs;
    fs.skip_parent = argc == 5 && std::string(argv[4]) == "--faulty-parent";
    if (!fs.make_dir(root).is_ok()) return 1;
    std::vector<FirstOpenFs> cuts;
    std::vector<std::string> ops;
    fs.set_step_observer([&](const char* op, const std::string& path) {
        cuts.push_back(fs);
        ops.emplace_back(path == root ? "parent" : op);
    });
    std::unique_ptr<Store> s;
    if (!Store::open(fs, dir, {}, s).is_ok() || !put_first(*s)) return 1;
    fs.set_step_observer({});
    cuts.push_back(fs);
    ops.emplace_back("ack");

    std::ofstream out;
    if (trace) {
        out.open(argv[3]);
        out << "---- MODULE FirstOpenData ----\nTrace == <<\n";
    }
    for (std::size_t i = 0; i < cuts.size(); ++i) {
        auto& image = cuts[i];
        image.set_step_observer({});
        const bool published = image.published;
        image.clean_reboot();
        if (!published) image.mark_dir_removed(dir);
        std::unique_ptr<Store> restored;
        if (!Store::open(image, dir, {}, restored).is_ok()) return 1;
        const auto row = restored->get("cards", "one");
        const bool recovered = restored->seq() == 1 && row && row->value == Bytes{42};
        if (trace) {
            out << (i ? ",\n" : "") << "[op |-> \"" << ops[i] << "\", published |-> "
                << (published ? "TRUE" : "FALSE") << ", recovered |-> " << (recovered ? "TRUE" : "FALSE") << "]";
        } else if (ops[i] == "ack" ? !recovered : (restored->seq() != 0 || row)) {
            std::fprintf(stderr, "wrong recovery at %s, seq %llu\n", ops[i].c_str(),
                         static_cast<unsigned long long>(restored->seq()));
            return 1;
        }
        if (!recovered && !put_first(*restored)) return 1;
    }
    if (trace) out << "\n>>\n";
    if (!check_replay(trace ? &out : nullptr, argc == 5 && std::string(argv[4]) == "--faulty-replay")) {
        std::fprintf(stderr, "writable replay failed to survive power loss\n");
        return 1;
    }
    if (trace) {
        out << "====\n";
        out.close();
        if (!out) return 1;
    } else if (!check_parents()) {
        std::fprintf(stderr, "wrong store parent directory\n");
        return 1;
    } else if (!check_retry()) {
        std::fprintf(stderr, "parent flush failure or retry mishandled\n");
        return 1;
    }
    std::printf("first open records %zu\n", cuts.size());
    return 0;
}
