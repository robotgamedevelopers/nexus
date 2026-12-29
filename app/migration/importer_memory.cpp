// The memory kind (docs/design/import-decisions.md, kind 6: shared, moved into the AI's home at the switch). A memory
// ais.json names is the AI's own directory: v2 uses it where it is. One it does not name is inside v1's directory
// (<v1>/ais/<AI>/memory, v1.0.80 src/server/home.h aiMemoryDir). While v1 runs v2 shares that one in place; at the switch it
// is brought to <to>/ais/<AI>/memory, beside the mark (<to>/ais/<AI>/memory-from-v1) by which the engine moves it into the
// AI's home at its first open and uses no other from then on (app/engine/imported_memory.h). v1's copy stays as it was.
//
// Count: the memories. SHA-256 over "<path under --to>\n<length>\n<sha256>\n" for each file, in order.
#include "importer.h"
#include "importer_v1_state.h"
#include "v1_parsers.h"
#include "v1_types.h"

#include <algorithm>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace nexus::app::migration {

namespace {

constexpr std::string_view kKind = "memory";
constexpr std::string_view kMark = "memory-from-v1";  // app/engine/imported_memory.h kImportedMemoryMark

class MemoryKind final : public ImportKind {
public:
    std::string_view name() const noexcept override { return kKind; }

    Status read(V1Source& v1) override {
        memories_.clear();
        read_notices_.clear();
        links_ = 0;
        V1Registry roster;
        bool present = false;
        if (const Status st = read_v1_roster(v1, kKind, roster, present); !st.ok()) return st;
        if (!present) return Status::Ok();
        std::size_t shared = 0;
        for (const V1Ai& ai : roster.ais) {
            const bool on = !ai.memory_dir.empty() || ai.memory_on.value_or(roster.memory_default);
            if (!on) continue;
            if (!ai.memory_dir.empty() || !v1.stopped()) {
                ++shared;
                continue;
            }
            Memory m;
            m.dir = "ais/" + ai.name + "/memory";
            bool exists = false;
            if (const Status st = collect(v1, m.dir, m, exists); !st.ok()) return st;
            if (m.files.empty()) continue;  // none, or an empty one: v2 makes its own
            m.mark = "ais/" + ai.name + "/" + std::string(kMark);
            memories_.push_back(std::move(m));
        }
        if (shared != 0) {
            read_notices_.push_back(std::to_string(shared) + (shared == 1 ? " memory is used where v1 has it"
                                                                          : " memories are used where v1 has them") +
                                    (v1.stopped() ? " (ais.json names them)" : ", and not copied: v1 is running"));
        }
        if (links_ != 0) {
            read_notices_.push_back(std::to_string(links_) + (links_ == 1 ? " link inside a memory is" : " links inside memories are") +
                                    " not carried: only files with one name are");
        }
        return Status::Ok();
    }

    Status write(V1Source& v1, ImportSink& v2) override {
        tally_ = KindTally{};
        std::string summed;
        for (const Memory& m : memories_) {
            for (const std::string& d : m.dirs) {
                if (const Status st = v2.make_dirs(d); !st.ok()) return st;
            }
            for (const std::string& f : m.files) {
                std::unique_ptr<ImportFile> file;
                if (const Status st = v2.create_file(f, file); !st.ok()) return st;
                bool exists = false;
                const Status st = v1.stream_file(f, [&](std::string_view piece) { return file->append(piece); }, exists,
                                                 kV1WholeFile, V1Growth::Still);
                if (!st.ok()) return st;
                if (const Status done = file->finish(); !done.ok()) return done;
                const V1ReadRecord& got = v1.reads().back();
                summed += f + "\n" + std::to_string(got.size) + "\n" + got.sha256 + "\n";
            }
            if (const Status st = v2.write_file(m.mark, ""); !st.ok()) return st;
        }
        tally_.count = memories_.size();
        tally_.sha256 = sha256_hex_str(summed);
        return Status::Ok();
    }

    KindTally tally() const override { return tally_; }
    std::vector<std::string> notices() const override { return read_notices_; }

private:
    struct Memory {
        std::string dir, mark;
        std::vector<std::string> dirs, files;
    };

    // One that cannot be read stays in v1, and is named; the rest of the memory comes.
    Status left(const std::string& path, const Status& st) {
        if (st.code != StatusCode::Refused) return st;
        read_notices_.push_back(kCameWithout + path + ": " + st.message);
        return Status::Ok();
    }

    Status collect(V1Source& v1, const std::string& dir, Memory& m, bool& exists) {
        std::vector<V1DirEntry> entries;
        if (const Status st = v1.list_dir_kept(dir, entries, exists, V1Growth::Still); !st.ok() || !exists) return left(dir, st);
        m.dirs.push_back(dir);
        for (const V1DirEntry& e : entries) {
            const std::string path = dir + "/" + e.name;
            if (e.type == V1DirEntry::Type::Dir) {
                bool there = false;
                if (const Status st = collect(v1, path, m, there); !st.ok()) return st;
            } else if (e.type == V1DirEntry::Type::File && !e.shared) {
                bool there = false;
                const Status st = v1.stream_file(path, [](std::string_view) { return Status::Ok(); }, there, kV1WholeFile,
                                                 V1Growth::Still);
                if (st.code == StatusCode::Refused) {
                    if (const Status go = left(path, st); !go.ok()) return go;
                    continue;
                }
                if (!st.ok()) return st;
                m.files.push_back(path);
            } else {
                ++links_;
            }
        }
        return Status::Ok();
    }

    std::vector<Memory> memories_;
    std::size_t links_ = 0;
    std::vector<std::string> read_notices_;
    KindTally tally_;
};

}  // namespace

std::unique_ptr<ImportKind> make_memory_kind() { return std::make_unique<MemoryKind>(); }

}  // namespace nexus::app::migration
