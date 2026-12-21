// v1 parity, PORTS row 53 (v1.0.72, #1841 part): a write is refused when committed journal bytes are missing.
// The log, snapshot and committed floor stay unchanged, and restoring the history lets the write be retried.
//
// Drives the v2 home, the A2 store (app/store/journal.cpp under S5 scripts/fleet/records.star), on MemFs (no real
// files, time or network) with the cases in tests/fixtures/v1-parity/row-53/cases.tsv; see that directory's README
// for the v1 source lines and the v1 -> v2 mapping.
//
//   row53_journal_committed_bytes_test <path to cases.tsv>
//
// Exit 0 when every case matches v1, 1 when any does not, and 2 when the fixture cannot be read.

#include "store.h"

#include <cstdio>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::store;

const char* const kDir = "store";

struct Case {
    std::string name;
    std::string setup;
    std::string damage;
    std::string write;
    std::string expect;
    std::string files_after;
    std::string retry;
    std::string v1_message;
    std::string v1_source;
};

struct Put {
    std::string kind;
    std::string key;
    std::string value;
};

// One file's state: present or not, and its bytes.
struct FileState {
    bool present = false;
    Bytes bytes;

    bool operator==(const FileState& o) const { return present == o.present && bytes == o.bytes; }
};

std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out;
    std::string cur;
    std::istringstream in(s);
    while (std::getline(in, cur, sep)) {
        out.push_back(cur);
    }
    if (!s.empty() && s.back() == sep) {
        out.emplace_back();
    }
    return out;
}

bool parse_put(const std::string& step, Put& out) {
    // "put kind/key=value"
    const std::string prefix = "put ";
    if (step.compare(0, prefix.size(), prefix) != 0) {
        return false;
    }
    const std::string rest = step.substr(prefix.size());
    const auto slash = rest.find('/');
    const auto eq = rest.find('=');
    if (slash == std::string::npos || eq == std::string::npos || eq < slash) {
        return false;
    }
    out.kind = rest.substr(0, slash);
    out.key = rest.substr(slash + 1, eq - slash - 1);
    out.value = rest.substr(eq + 1);
    return !out.kind.empty() && !out.key.empty();
}

bool read_cases(const char* path, std::vector<Case>& out) {
    std::ifstream in(path);
    if (!in) {
        return false;
    }
    std::string line;
    bool header = true;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty()) {
            continue;
        }
        if (header) {
            header = false;
            continue;
        }
        const auto f = split(line, '\t');
        if (f.size() != 9) {
            std::fprintf(stderr, "fixture line has %zu fields, want 9: %s\n", f.size(), line.c_str());
            return false;
        }
        out.push_back(Case{f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8]});
    }
    return !out.empty();
}

FileState file_state(MemFs& fs, const std::string& name) {
    FileState st;
    std::vector<std::string> names;
    if (!fs.list(kDir, names).is_ok()) {
        return st;
    }
    for (const auto& n : names) {
        if (n == name) {
            st.present = fs.read_whole(std::string(kDir) + "/" + name, st.bytes).is_ok();
        }
    }
    return st;
}

Status put_file(MemFs& fs, const std::string& name, const FileState& st) {
    const std::string path = std::string(kDir) + "/" + name;
    std::vector<std::string> names;
    Status ls = fs.list(kDir, names);
    if (!ls.is_ok()) {
        return ls;
    }
    for (const auto& n : names) {
        if (n == name) {
            Status rm = fs.remove(path);
            if (!rm.is_ok()) {
                return rm;
            }
        }
    }
    if (st.present) {
        Status wn = fs.write_new(path, st.bytes);
        if (!wn.is_ok()) {
            return wn;
        }
    }
    return fs.sync_dir(kDir);
}

Status commit_put(Store& s, const Put& p, std::uint64_t& seq) {
    return s.transact(
        [&](Transaction& tx) { return tx.put(p.kind, p.key, Bytes(p.value.begin(), p.value.end())); }, &seq);
}

// Open the store and try one write. Refused means open or the commit failed; the reason is kept.
bool try_write(MemFs& fs, const Put& p, std::uint64_t& seq, std::string& why) {
    seq = 0;
    std::unique_ptr<Store> s;
    Status so = Store::open(fs, kDir, OpenOptions{}, s);
    if (!so.is_ok()) {
        why = "open: " + so.message();
        return false;
    }
    Status sc = commit_put(*s, p, seq);
    (void)s->close();
    if (!sc.is_ok()) {
        why = "write: " + sc.message();
        seq = 0;
        return false;
    }
    return true;
}

bool parse_seq(const std::string& field, std::uint64_t& out) {
    const auto at = field.find("seq=");
    if (at == std::string::npos) {
        return false;
    }
    out = std::stoull(field.substr(at + 4));
    return true;
}

// Runs one case; returns the failures (empty: matches v1).
std::vector<std::string> run(const Case& c) {
    std::vector<std::string> fails;
    MemFs fs;

    // Setup: a fresh store, then each step committed in order.
    {
        std::unique_ptr<Store> s;
        Status so = Store::open(fs, kDir, OpenOptions{}, s);
        if (!so.is_ok()) {
            return {"setup open failed: " + so.message()};
        }
        if (c.setup != "-") {
            for (const auto& step : split(c.setup, ';')) {
                if (step == "compact") {
                    Status sc = s->compact();
                    if (!sc.is_ok()) {
                        return {"setup compact failed: " + sc.message()};
                    }
                    continue;
                }
                Put p;
                std::uint64_t seq = 0;
                if (!parse_put(step, p)) {
                    return {"setup step not understood: " + step};
                }
                Status sp = commit_put(*s, p, seq);
                if (!sp.is_ok()) {
                    return {"setup write failed: " + sp.message()};
                }
            }
        }
        (void)s->close();
    }
    const FileState committed_log = file_state(fs, "log");

    // Damage.
    if (c.damage == "remove-log") {
        Status st = put_file(fs, "log", FileState{});
        if (!st.is_ok()) {
            return {"damage failed: " + st.message()};
        }
    } else if (c.damage == "drop-last-log-byte") {
        if (!committed_log.present || committed_log.bytes.empty()) {
            return {"damage: no committed log bytes to shorten"};
        }
        FileState shorter = committed_log;
        shorter.bytes.pop_back();
        Status st = put_file(fs, "log", shorter);
        if (!st.is_ok()) {
            return {"damage failed: " + st.message()};
        }
    } else if (c.damage != "none") {
        return {"damage not understood: " + c.damage};
    }
    const FileState damaged_log = file_state(fs, "log");
    const FileState damaged_snapshot = file_state(fs, "snapshot");
    const FileState floor_before = file_state(fs, "log.floor");

    // The write.
    Put w;
    if (!parse_put(c.write, w)) {
        return {"write not understood: " + c.write};
    }
    std::uint64_t seq = 0;
    std::string why;
    const bool accepted = try_write(fs, w, seq, why);
    if (c.expect == "refused") {
        if (!floor_before.present || floor_before.bytes.empty()) {
            fails.push_back("missing or empty committed log floor before refusal");
        }
        if (accepted) {
            fails.push_back("write accepted as seq " + std::to_string(seq) +
                            ", v1 refuses it (v1: \"" + c.v1_message + "\")");
        } else {
            // Require evidence that recovery used the full pre-damage length, including after compaction.
            const auto reason = "missing committed log bytes (expected " + std::to_string(committed_log.bytes.size()) +
                                ", got " + std::to_string(damaged_log.bytes.size()) + ")";
            if (why.find(reason) == std::string::npos) {
                fails.push_back("expected refusal for " + reason + ", got " + why);
            }
        }
        if (!(file_state(fs, "log.floor") == floor_before)) {
            fails.push_back("the committed log floor changed during refusal");
        }
    } else {
        std::uint64_t want = 0;
        if (!parse_seq(c.expect, want)) {
            return {"expect not understood: " + c.expect};
        }
        if (!accepted) {
            fails.push_back("write refused (" + why + "), v1 commits it as seq " + std::to_string(want));
        } else if (seq != want) {
            fails.push_back("write committed as seq " + std::to_string(seq) + ", v1 gives " + std::to_string(want));
        }
    }

    // The files.
    const FileState log_after = file_state(fs, "log");
    const FileState snapshot_after = file_state(fs, "snapshot");
    if (c.files_after == "unchanged") {
        if (!(log_after == damaged_log)) {
            fails.push_back(std::string("the journal changed: ") +
                            (damaged_log.present ? std::to_string(damaged_log.bytes.size()) + " bytes" : "absent") +
                            " -> " +
                            (log_after.present ? std::to_string(log_after.bytes.size()) + " bytes" : "absent") +
                            " (v1 leaves it as it was)");
        }
        if (!(snapshot_after == damaged_snapshot)) {
            fails.push_back("the snapshot changed (v1 leaves state.json as it was)");
        }
    } else if (c.files_after == "log-present") {
        if (!log_after.present) {
            fails.push_back("no journal after the write");
        }
    } else {
        return {"files_after not understood: " + c.files_after};
    }

    // Retry after restoring the committed journal.
    if (c.retry != "-") {
        std::uint64_t want = 0;
        if (c.retry.compare(0, 12, "restore-log ") != 0 || !parse_seq(c.retry, want)) {
            return {"retry not understood: " + c.retry};
        }
        Status st = put_file(fs, "log", committed_log);
        if (!st.is_ok()) {
            fails.push_back("restoring the journal failed: " + st.message());
            return fails;
        }
        std::uint64_t retry_seq = 0;
        std::string retry_why;
        if (!try_write(fs, w, retry_seq, retry_why)) {
            fails.push_back("retry after restore refused (" + retry_why + "), v1 commits it as seq " +
                            std::to_string(want));
        } else if (retry_seq != want) {
            fails.push_back("retry after restore committed as seq " + std::to_string(retry_seq) + ", v1 gives " +
                            std::to_string(want));
        }
    }
    return fails;
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s <tests/fixtures/v1-parity/row-53/cases.tsv>\n", argv[0]);
        return 2;
    }
    std::vector<Case> cases;
    if (!read_cases(argv[1], cases)) {
        std::fprintf(stderr, "cannot read fixture %s\n", argv[1]);
        return 2;
    }
    int failed = 0;
    for (const auto& c : cases) {
        const auto fails = run(c);
        if (fails.empty()) {
            std::printf("PASS %s\n", c.name.c_str());
            continue;
        }
        ++failed;
        std::printf("FAIL %s (%s)\n", c.name.c_str(), c.v1_source.c_str());
        for (const auto& f : fails) {
            std::printf("  %s\n", f.c_str());
        }
    }
    std::printf("%d of %zu cases match v1\n", static_cast<int>(cases.size()) - failed, cases.size());
    return failed == 0 ? 0 : 1;
}
