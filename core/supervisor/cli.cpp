// nexus core CLI: boot verbs (origin-guarded install) plus plain recovery subcommands (`status`, `logs`, `rollback`,
// `last-good`, `shun`) usable both inside the bare rescue PTY shell and over ssh.
#include "supervisor/supervisor.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>

#include "boot/boot.h"
#include "held/held.h"
#include "interface/interface.h"
#include "record/record.h"

namespace nexus::core::supervisor {

namespace {

std::string read_link_id(const std::string& root, const char* name) {
    std::string text;
    if (!platform::read_file(root + "/" + name, 128, text).ok()) return "(none)";
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
    return text.empty() ? "(none)" : text;
}

bool file_present(const std::string& path) {
    std::string tmp;
    Status s = platform::read_file(path, 0, tmp);
    return s.ok() || s.code == Code::too_long;
}

std::string boot_build_state(const std::string& root, const std::string& id) {
    if (id.empty() || id == "(none)") return "none";
    const std::string dir = root + "/cores/" + id;
    if (file_present(dir + "/refused")) return "refused";
    if (file_present(dir + "/good")) return "good";
    if (file_present(dir + "/tried")) return "tried";
    return "unstarted";
}

class RecordHeldTable : public held::HeldTable {
public:
    explicit RecordHeldTable(std::string root) : root_(std::move(root)) {}
    Status load(held::HeldSnapshot& out) override {
        out = held::HeldSnapshot{};
        record::CoreRecord rec;
        Status s = record::load_snapshot(root_, rec, nullptr, true);
        if (!s.ok()) return s;
        for (const auto& hp : rec.held_processes) {
            held::HeldRecord r;
            r.id = std::strtoull(hp.id.c_str(), nullptr, 10);
            r.core_epoch = hp.generation;
            r.pid = hp.pid;
            r.kind = hp.kind;
            r.state = hp.pid > 0 ? held::State::running : held::State::lost;
            out.records.push_back(std::move(r));
            if (r.id >= out.next_id) out.next_id = r.id + 1;
            if (hp.generation > out.last_core_epoch) out.last_core_epoch = hp.generation;
        }
        return Status{};
    }
    Status save_meta(held::HeldId, held::Epoch) override { return Status{}; }
    Status upsert(const held::HeldRecord&) override { return Status{}; }
    Status remove(held::HeldId) override { return Status{}; }

private:
    std::string root_;
};

int cmd_status(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) {
    if (args.size() != 2) {
        std::fprintf(err, "usage: core status ROOT\n");
        return 2;
    }
    const std::string& root = args[1];
    if (!platform::directory_exists(root)) {
        std::fprintf(err, "nexus core status: root '%s' not found\n", root.c_str());
        return 1;
    }
    record::CoreRecord rec;
    record::LoadInfo linfo;
    Status rs = record::load_snapshot(root, rec, &linfo, true);
    if (!rs.ok()) {
        std::fprintf(err, "nexus core status: record unreadable (%s)\n", rs.what.c_str());
        return 1;
    }
    record::StorageStatus st;
    (void)record::inspect_storage(root, st);
    const std::string cur = read_link_id(root, "current");
    const std::string fb = read_link_id(root, "fallback");
    const char* app_phase = !rec.rescue_reason.empty() || rec.last_good.id.empty() ? "rescue"
                            : (rec.probation.active ? "probation" : "running");

    std::fprintf(out, "root=%s\n", root.c_str());
    std::fprintf(out, "boot.current=%s (%s)\n", cur.c_str(), boot_build_state(root, cur).c_str());
    std::fprintf(out, "boot.fallback=%s (%s)\n", fb.c_str(), boot_build_state(root, fb).c_str());
    std::fprintf(out, "storage.slots=%s active_slot=%d generation=%llu ballast_bytes=%llu\n",
                 st.slots_present ? "ready" : "none", st.active_slot,
                 static_cast<unsigned long long>(st.generation),
                 static_cast<unsigned long long>(st.ballast_size));
    std::fprintf(out, "app.phase=%s\n", app_phase);
    std::fprintf(out, "app.last_good=%s\n", rec.last_good.id.empty() ? "(none)" : rec.last_good.id.c_str());
    std::fprintf(out, "app.good_ring=");
    if (rec.good_ring.empty()) std::fprintf(out, "(empty)");
    for (std::size_t i = 0; i < rec.good_ring.size(); ++i) {
        std::fprintf(out, "%s%s", i == 0 ? "" : ",", rec.good_ring[i].id.c_str());
    }
    std::fprintf(out, "\napp.probation=%s\n", rec.probation.active ? rec.probation.candidate.id.c_str() : "(none)");
    if (!rec.rescue_reason.empty()) {
        std::fprintf(out, "app.rescue_build=%s\napp.rescue_reason=%s\n",
                     rec.rescue_build.empty() ? "(none)" : rec.rescue_build.c_str(), rec.rescue_reason.c_str());
    }
    std::fprintf(out, "app.shun_count=%zu\n", rec.shun.size());
    for (const auto& s : rec.shun) {
        std::fprintf(out, "  shun %s: %s\n", s.id.c_str(), s.reason.c_str());
    }
    std::fprintf(out, "app.held=%zu handover_bytes=%zu next_frame_seq=%llu\n",
                 rec.held_processes.size(), rec.handover.size(), static_cast<unsigned long long>(rec.next_frame_seq));
    return 0;
}

int cmd_logs(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) {
    if (args.size() < 2 || args.size() > 3) {
        std::fprintf(err, "usage: core logs ROOT [LINES]\n");
        return 2;
    }
    const std::string& root = args[1];
    if (!platform::directory_exists(root)) {
        std::fprintf(err, "nexus core logs: root '%s' not found\n", root.c_str());
        return 1;
    }
    std::size_t want_lines = 100;
    if (args.size() == 3) {
        char* end = nullptr;
        long n = std::strtol(args[2].c_str(), &end, 10);
        if (end == args[2].c_str() || *end != '\0' || n <= 0 || n > 10000) {
            std::fprintf(err, "nexus core logs: invalid line count '%s'\n", args[2].c_str());
            return 2;
        }
        want_lines = static_cast<std::size_t>(n);
    }
    std::string log_text;
    Status ls = platform::read_file(root + "/boot.log", std::size_t(4) << 20, log_text);
    if (ls.code == Code::too_long) {
        std::fprintf(out, "(boot.log > 4 MiB; inspect directly on disk)\n");
    } else if (ls.ok() && !log_text.empty()) {
        std::vector<std::string> lines;
        std::size_t pos = 0;
        while (pos < log_text.size()) {
            std::size_t nl = log_text.find('\n', pos);
            lines.push_back(nl == std::string::npos ? log_text.substr(pos) : log_text.substr(pos, nl - pos));
            if (nl == std::string::npos) break;
            pos = nl + 1;
        }
        const std::size_t start = lines.size() > want_lines ? lines.size() - want_lines : 0;
        for (std::size_t i = start; i < lines.size(); ++i) std::fprintf(out, "%s\n", lines[i].c_str());
    } else {
        std::fprintf(out, "(no boot.log yet)\n");
    }
    record::CoreRecord rec;
    if (record::load_snapshot(root, rec, nullptr, true).ok()) {
        if (!rec.rescue_reason.empty()) {
            std::fprintf(out, "rescue_reason: %s (%s)\n", rec.rescue_reason.c_str(),
                         rec.rescue_build.empty() ? "-" : rec.rescue_build.c_str());
        }
        for (const auto& s : rec.shun) {
            std::fprintf(out, "shun: %s (%s)\n", s.id.c_str(), s.reason.c_str());
        }
    }
    std::vector<std::string> cores;
    if (platform::list_directory(root + "/cores", cores).ok()) {
        for (const auto& cid : cores) {
            std::string ref;
            if (platform::read_file(root + "/cores/" + cid + "/refused", 1024, ref).ok()) {
                while (!ref.empty() && ref.back() == '\n') ref.pop_back();
                std::fprintf(out, "core_refused %s: %s\n", cid.c_str(), ref.c_str());
            }
        }
    }
    return 0;
}

Status save_with_reserve(const std::string& root, const record::CoreRecord& rec) {
    platform::EmergencyFdReserve reserve;
    (void)reserve.reserve(8);
    record::WriteOptions wopts;
    wopts.fd_reserve = &reserve;
    return record::save(root, rec, wopts);
}

int cmd_rollback(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) {
    if (args.size() < 2 || args.size() > 3) {
        std::fprintf(err, "usage: core rollback ROOT [BUILD_ID]\n");
        return 2;
    }
    const std::string& root = args[1];
    record::CoreRecord rec;
    record::LoadInfo linfo;
    Status s = record::load(root, rec, &linfo, true);
    if (!s.ok()) {
        std::fprintf(err, "nexus core rollback: load failed (%s)\n", s.what.c_str());
        return 1;
    }
    FileRecordStore fs_store(root);
    std::string target = args.size() == 3 ? args[2] : std::string();
    if (target.empty()) {
        if (rec.probation.active && !rec.last_good.id.empty()) {
            s = record::rollback_probation(rec, "cli rollback", 0);
            if (s.ok()) target = rec.last_good.id;
        } else if (rec.good_ring.size() >= 2 && rec.good_ring[0].id == rec.last_good.id) {
            target = rec.good_ring[1].id;
            if (!fs_store.is_placed(target)) {
                s = {Code::not_found, 0, "target build " + target + " missing on disk"};
                target.clear();
            } else {
                s = record::step_back_good_ring(rec, "cli rollback", 0);
            }
        } else if (!rec.good_ring.empty()) {
            target = rec.good_ring[0].id;
        } else {
            target = rec.last_good.id;
        }
    } else {
        if (!valid_build_id(target) || !fs_store.is_placed(target)) {
            std::fprintf(err, "nexus core rollback: build '%s' not placed under %s/apps/\n", target.c_str(), root.c_str());
            return 1;
        }
        ManifestInfo mf;
        if (!(s = fs_store.read_manifest_info(target, mf)).ok() || !(s = fs_store.verify_placed_package(target, default_verifier())).ok()) {
            std::fprintf(err, "nexus core rollback: verification failed (%s)\n", s.what.c_str());
            return 1;
        }
        if (rec.probation.active) (void)record::rollback_probation(rec, "cli rollback superseded", 0);
        (void)record::unshun_build(rec, target);
        s = record::set_last_good(rec, {target, root + "/apps/" + target, mf.schema.major, mf.schema.minor, 0, 0});
    }
    if (!s.ok() || target.empty()) {
        const std::string fb = read_link_id(root, "fallback");
        if (fb != "(none)" && boot_build_state(root, fb) == "good" && read_link_id(root, "current") != fb) {
            Status bs = platform::durable_replace(root + "/current", (fb + "\n").data(), fb.size() + 1);
            if (!bs.ok() && platform::is_no_space(bs)) {
                bool rel = false;
                if (record::release_ballast(root, &rel).ok() && rel) {
                    bs = platform::durable_replace(root + "/current", (fb + "\n").data(), fb.size() + 1);
                }
            }
            if (bs.ok()) {
                std::fprintf(out, "rolled back boot current to fallback %s\n", fb.c_str());
                return 0;
            }
        }
        std::fprintf(err, "nexus core rollback: no usable rollback target (%s)\n",
                     s.ok() ? "empty good_ring" : s.what.c_str());
        return 1;
    }
    rec.rescue_build.clear();
    rec.rescue_reason.clear();
    s = save_with_reserve(root, rec);
    if (!s.ok()) {
        std::fprintf(err, "nexus core rollback: save failed (%s)\n", s.what.c_str());
        return 1;
    }
    std::fprintf(out, "rolled back to %s\n", target.c_str());
    return 0;
}

int cmd_last_good(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) {
    if (args.size() != 2) {
        std::fprintf(err, "usage: core last-good ROOT\n");
        return 2;
    }
    const std::string& root = args[1];
    record::CoreRecord rec;
    Status s = record::load(root, rec, nullptr, true);
    if (!s.ok()) {
        std::fprintf(err, "nexus core last-good: load failed (%s)\n", s.what.c_str());
        return 1;
    }
    FileRecordStore fs_store(root);
    std::string chosen;
    auto usable = [&](const std::string& id) {
        if (id.empty() || record::is_shunned(rec, id) || !fs_store.is_placed(id)) return false;
        return fs_store.verify_placed_package(id, default_verifier()).ok();
    };
    if (usable(rec.last_good.id)) chosen = rec.last_good.id;
    else {
        for (const auto& g : rec.good_ring) {
            if (usable(g.id)) { chosen = g.id; break; }
        }
    }
    if (chosen.empty()) {
        std::fprintf(err, "nexus core last-good: no verified usable build in good_ring\n");
        return 1;
    }
    if (rec.probation.active) (void)record::rollback_probation(rec, "cli last-good recovery", 0);
    rec.rescue_build.clear();
    rec.rescue_reason.clear();
    if (rec.last_good.id != chosen) {
        ManifestInfo mf{};
        (void)fs_store.read_manifest_info(chosen, mf);
        (void)record::set_last_good(rec, {chosen, root + "/apps/" + chosen, mf.schema.major, mf.schema.minor, 0, 0});
    }
    s = save_with_reserve(root, rec);
    if (!s.ok()) {
        std::fprintf(err, "nexus core last-good: save failed (%s)\n", s.what.c_str());
        return 1;
    }
    std::fprintf(out, "last_good=%s\n", chosen.c_str());
    return 0;
}

int cmd_shun(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) {
    if (args.size() < 2) {
        std::fprintf(err, "usage: core shun ROOT [list | clear BUILD_ID | BUILD_ID [REASON]]\n");
        return 2;
    }
    const std::string& root = args[1];
    if (args.size() == 2 || (args.size() == 3 && args[2] == "list")) {
        record::CoreRecord rec;
        Status s = record::load_snapshot(root, rec, nullptr, true);
        if (!s.ok()) {
            std::fprintf(err, "nexus core shun: load failed (%s)\n", s.what.c_str());
            return 1;
        }
        if (rec.shun.empty()) {
            std::fprintf(out, "(none)\n");
            return 0;
        }
        for (const auto& e : rec.shun) {
            std::fprintf(out, "%s %s\n", e.id.c_str(), e.reason.c_str());
        }
        return 0;
    }
    record::CoreRecord rec;
    Status s = record::load(root, rec, nullptr, true);
    if (!s.ok()) {
        std::fprintf(err, "nexus core shun: load failed (%s)\n", s.what.c_str());
        return 1;
    }
    if (args[2] == "clear") {
        if (args.size() != 4) {
            std::fprintf(err, "usage: core shun ROOT clear BUILD_ID\n");
            return 2;
        }
        s = record::unshun_build(rec, args[3]);
        if (!s.ok()) {
            std::fprintf(err, "nexus core shun clear: %s\n", s.what.c_str());
            return 1;
        }
        if (!(s = save_with_reserve(root, rec)).ok()) {
            std::fprintf(err, "nexus core shun clear: save failed (%s)\n", s.what.c_str());
            return 1;
        }
        std::fprintf(out, "unshunned %s\n", args[3].c_str());
        return 0;
    }
    const std::string& id = args[2];
    if (!valid_build_id(id)) {
        std::fprintf(err, "nexus core shun: invalid build id '%s'\n", id.c_str());
        return 2;
    }
    std::string reason = args.size() >= 4 ? args[3] : "cli shun";
    for (std::size_t i = 4; i < args.size(); ++i) reason += " " + args[i];
    if (rec.probation.active && rec.probation.candidate.id == id) {
        s = record::rollback_probation(rec, reason, 0);
    } else if (rec.last_good.id == id) {
        s = record::step_back_good_ring(rec, reason, 0);
    } else {
        s = record::shun_build(rec, id, reason, 0);
    }
    if (!s.ok()) {
        std::fprintf(err, "nexus core shun: %s\n", s.what.c_str());
        return 1;
    }
    if (!(s = save_with_reserve(root, rec)).ok()) {
        std::fprintf(err, "nexus core shun: save failed (%s)\n", s.what.c_str());
        return 1;
    }
    std::fprintf(out, "shunned %s\n", id.c_str());
    return 0;
}

}  // namespace

int recovery_verb(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) {
    const std::string word = args.empty() ? std::string() : args[0];
    if (word == "status") return cmd_status(args, out, err);
    if (word == "logs") return cmd_logs(args, out, err);
    if (word == "rollback") return cmd_rollback(args, out, err);
    if (word == "last-good") return cmd_last_good(args, out, err);
    if (word == "shun") return cmd_shun(args, out, err);
    if (word == "install" && args.size() == 3) {
        RecordHeldTable table(args[1]);
        std::string id;
        Status s = held::install(args[1], args[2], id, &table);
        if (!s.ok()) {
            std::fprintf(err, "nexus core install: %s\n", s.what.c_str());
            return 1;
        }
        std::fprintf(out, "installed %s as current; it starts at the launcher's next start\n", id.c_str());
        return 0;
    }
    if (word == "boot" || word == "install" || word == "install-boot" || word == "mark-good" || word == "service") {
        return boot::verb(args);
    }
    std::fprintf(err, "usage: core <status|logs|rollback|last-good|shun|boot|install|install-boot|mark-good|service> ...\n");
    return 2;
}

int cli_main(int argc, char** argv, std::FILE* out, std::FILE* err) {
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
    return recovery_verb(args, out, err);
}

}  // namespace nexus::core::supervisor
