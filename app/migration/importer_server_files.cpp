// The kinds that carry files of v1's server directory as they are, to the same place under <to> (row 5.3;
// docs/design/import-decisions.md, kinds 7, 11, 12 and 16):
//   cairns            cairn/<session>/: nexus's own store of a session's notes (v1.0.80 tools/cairn/store.go), for an AI with
//                     no store of its own; the AIs' own are shared, and stay where they are
//   credential_names  nexus-config/credentials.json: which credential each account uses, by name (v2 reads it there:
//                     app/engine/outbound_tools.cpp); and ssh-identities.json, which ssh keys an AI may offer
//                     (app/engine/admin_guard_jobs.cpp reads it there)
//   fleet_config      fleet-config/state.json, history.jsonl, commit-guard and profiles/ (tools/config/local.go, fleet_job.go), not
//                     fleet-config/runs/, finished runs and their locks; nova-registry.json is importer_registry.cpp's
//   services          services.json: what the server keeps running (src/server/service_manifest.cpp)
// The last two are carried at the switch only (V1Source::stopped()): until then v1 changes them, and two servers must never
// run the same services. A file v1 itself refuses to read because another login could have written it is left, with a
// notice: the import never makes it trusted by copying it. So is anything that is not a plain file
// with one name (V1Source: or that and the name its own write began under).
#include "importer.h"
#include "importer_v1_state.h"
#include "v1_json.h"

#include "../../core/crypto/pq_sign.h"

#include "v1_parsers.h"

#include <cerrno>
#include <cstring>
#include <algorithm>
#include <functional>
#include <set>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::migration {

namespace {

struct Files {
    std::string_view kind;
    std::vector<std::string> roots;      // files and directories, from v1's own
    bool at_switch = false;
    bool only_mine = false;              // v1 reads one only when no other login can write it (ReadOwned, ownerPath)
    std::string what;                    // for the notices
    std::string above_too;               // a root whose directory must be only this login's to write as well
    std::vector<std::string> together;   // files that are one store: all of them or none
    std::string unread;                  // why nothing in v2 reads it yet; empty: something does
    std::function<Status(const std::string& rel, const std::string& bytes)> check;  // why one is not taken
};

class FilesKind final : public ImportKind {
public:
    explicit FilesKind(Files files) : of_(std::move(files)) {}
    std::string_view name() const noexcept override { return of_.kind; }

    Status read(V1Source& v1) override {
        found_.clear();
        notices_.clear();
        if (of_.at_switch && !v1.stopped()) {
            notices_.push_back("v1 is running: " + of_.what + " carried at the switch only");
            return Status::Ok();
        }
        left_.clear();
        for (const std::string& root : of_.roots) {
            // Of the profiles v1 asks the same of the directory above, and of nothing else (tools/config/fleet_job.go profile).
            if (root == of_.above_too) {
                const std::string above = root.substr(0, root.rfind('/'));
                std::string others;
                if (const Status st = v1_others_can_write(v1, above, others); !st.ok()) return st;
                if (!others.empty()) {
                    leave(root, "another login could write in " + above + ", so v1 does not read it");
                    continue;
                }
            }
            if (const Status st = walk(v1, root); !st.ok()) return st;
        }
        const auto one_left = std::find_if(of_.together.begin(), of_.together.end(), [&](const std::string& f) { return left_.count(f) != 0; });
        if (one_left != of_.together.end()) {
            const std::string first = *one_left;
            for (const std::string& f : of_.together) {
                const auto it = std::find_if(found_.begin(), found_.end(), [&](const Found& x) { return x.rel == f; });
                if (it == found_.end()) continue;
                found_.erase(it);
                leave(f, "it and " + first + " are one store");
            }
        }
        if (!found_.empty() && !of_.unread.empty()) notices_.push_back(of_.unread);
        return Status::Ok();
    }

    Status write(V1Source& v1, ImportSink& v2) override {
        // Checksum: SHA-256 over "<path>\n<length>\n<bytes>" for each file written, in order. Count: the files.
        nexus::core::crypto::Sha256Stream summed;
        std::set<std::string> made;
        for (const Found& f : found_) {
            if (const auto slash = f.rel.rfind('/'); slash != std::string::npos && made.insert(f.rel.substr(0, slash)).second) {
                if (const Status st = v2.make_dirs(f.rel.substr(0, slash)); !st.ok()) return st;
            }
            std::unique_ptr<ImportFile> out;
            if (const Status st = v2.create_file(f.rel, out); !st.ok()) return st;
            summed.update(f.rel + "\n" + std::to_string(f.size) + "\n");
            bool exists = false;
            const Status st = v1.stream_file(f.rel, [&](std::string_view piece) {
                summed.update(piece);
                return out->append(piece);
            }, exists, kV1WholeFile, v1.stopped() ? V1Growth::Still : V1Growth::Replaced);
            if (!st.ok()) return st;
            if (const Status fin = out->finish(); !fin.ok()) return fin;
        }
        tally_ = KindTally{found_.size(), summed.finish_hex()};
        return Status::Ok();
    }

    KindTally tally() const override { return tally_; }
    std::vector<std::string> notices() const override { return notices_; }

private:
    struct Found {
        std::string rel;
        std::uint64_t size = 0;
    };

    void leave(const std::string& rel, const std::string& why) {
        left_.insert(rel);
        notices_.push_back(kCameWithout + rel + " is not carried: " + why);
    }

    // `rel`, a file or a directory with all under it, in name order. Missing: nothing.
    Status walk(V1Source& v1, const std::string& rel) {
#if defined(_WIN32)
        (void)v1, (void)rel;
        return Status::Refused("import: not built for Windows");
#else
        struct stat st {};
        if (::fstatat(v1.root_fd(), rel.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) {
            if (errno != ENOENT && errno != ENOTDIR) return Status::IoError("import: lstat " + rel + ": " + std::strerror(errno));
            // Not there. The source records it, so that one made meanwhile is a change.
            std::string none;
            bool exists = false;
            return v1.read_file(rel, none, exists);
        }
        const bool dir = S_ISDIR(st.st_mode);
        std::string why;
        if (!dir && !S_ISREG(st.st_mode)) why = "it is not a plain file";
        else if (of_.only_mine) {
            if (const Status others = v1_others_can_write(v1, rel, why); !others.ok()) return others;
        }
        if (!why.empty()) {
            leave(rel, why);
            return Status::Ok();
        }
        if (dir) {
            std::vector<V1DirEntry> entries;
            bool exists = false;
            if (const Status ls = v1.list_dir_kept(rel, entries, exists); !ls.ok()) return ls;
            std::sort(entries.begin(), entries.end(), [](const V1DirEntry& a, const V1DirEntry& b) { return a.name < b.name; });
            for (const V1DirEntry& e : entries) {
                if (e.name.size() > 4 && e.name.compare(e.name.size() - 4, 4, ".tmp") == 0) continue;  // a write cut short
                if (const Status in = walk(v1, rel + "/" + e.name); !in.ok()) return in;
            }
            return Status::Ok();
        }
        std::string bytes;
        std::uint64_t size = 0;
        bool exists = false;
        const auto piece = [&](std::string_view p) {
            size += p.size();
            if (of_.check) bytes.append(p);
            return Status::Ok();
        };
        const bool log = rel.size() > 10 && rel.compare(rel.size() - 10, 10, "/log.jsonl") == 0;
        const V1Growth growth = v1.stopped() ? V1Growth::Still : log ? V1Growth::Appends : V1Growth::Replaced;
        if (const Status rs = v1.stream_file(rel, piece, exists, kV1WholeFile, growth); !rs.ok()) {
            if (rs.code != StatusCode::Refused) return rs;
            leave(rel, st.st_nlink == 1 ? rs.message : "it has two names");
            return Status::Ok();
        }
        if (!exists) return Status::Ok();
        if (of_.check) {
            if (const Status bad = of_.check(rel, bytes); !bad.ok()) {
                leave(rel, bad.message);
                return Status::Ok();
            }
        }
        found_.push_back(Found{rel, size});
        return Status::Ok();
#endif
    }

    Files of_;
    std::vector<Found> found_;
    std::set<std::string> left_;
    std::vector<std::string> notices_;
    KindTally tally_;
};

}  // namespace

std::unique_ptr<ImportKind> make_cairns_kind() {
    Files f;
    f.kind = "cairns";
    f.roots = {"cairn"};
    f.what = "nexus's per-session cairns are";
    f.unread = "nexus's per-session cairns are carried to cairn/; v2's nexus_cairn uses each AI's own store and does not read "
               "them yet";
    return std::make_unique<FilesKind>(std::move(f));
}

std::unique_ptr<ImportKind> make_credential_names_kind() {
    Files f;
    f.kind = "credential_names";
    f.roots = {"nexus-config/credentials.json", "ssh-identities.json"};
    f.only_mine = true;  // src/server/credentials.cpp
    f.what = "the credentials' names and the list of ssh keys the AIs may offer are";
    f.check = [](const std::string& rel, const std::string& bytes) {
        JsonValue list;
        if (rel == "ssh-identities.json") return parse_json(bytes, list);
        std::string canonical;
        return parse_v1_credentials_json(bytes, canonical);
    };
    return std::make_unique<FilesKind>(std::move(f));
}

std::unique_ptr<ImportKind> make_fleet_config_kind() {
    Files f;
    f.kind = "fleet_config";
    f.roots = {"fleet-config/state.json", "fleet-config/history.jsonl", "fleet-config/commit-guard", "fleet-config/profiles"};
    f.above_too = "fleet-config/profiles";
    f.at_switch = true;
    f.only_mine = true;
    f.together = {"fleet-config/state.json", "fleet-config/history.jsonl"};
    f.what = "the fleet's configuration is";
    f.unread = "the fleet's configuration is carried to fleet-config/, but v2's nexus_config and nexus_fleet do not read it yet";
    return std::make_unique<FilesKind>(std::move(f));
}

std::unique_ptr<ImportKind> make_services_kind() {
    Files f;
    f.kind = "services";
    f.roots = {"services.json"};
    f.at_switch = true;
    f.only_mine = true;
    f.what = "the services' manifest is";
    f.unread = "services.json is carried, but nothing in v2 starts services yet: none of them runs after the switch";
    return std::make_unique<FilesKind>(std::move(f));
}

}  // namespace nexus::app::migration
