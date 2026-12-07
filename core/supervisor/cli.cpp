// nexus core CLI: boot verbs (origin-guarded install) plus locked recovery subcommands (`status`, `logs`, `rollback`,
// `last-good`, `shun`) usable both inside the bare rescue PTY shell and over ssh.
#include "supervisor/supervisor.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <thread>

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

bool file_present(const std::string& path) { std::string tmp; Status s = platform::read_file(path, 0, tmp); return s.ok() || s.code == Code::too_long; }

std::string boot_build_state(const std::string& root, const std::string& id) {
    if (id.empty() || id == "(none)") return "none";
    const std::string dir = root + "/cores/" + id;
    return file_present(dir + "/refused") ? "refused" : (file_present(dir + "/good") ? "good" : (file_present(dir + "/tried") ? "tried" : "unstarted"));
}

int cli_err(std::FILE* err, const char* what, const Status& s) { std::fprintf(err, "%s (%s)\n", what, s.what.c_str()); return 1; }

Status update_record_locked(const std::string& root, const std::function<Status(record::CoreRecord&)>& fn) {
    platform::EmergencyFdReserve reserve; (void)reserve.reserve(8);
    record::WriteOptions wopts; wopts.fd_reserve = &reserve;
    Status s;
    for (int tries = 0; tries < 50; ++tries) {
        s = record::update(root, fn, wopts);
        if (s.code != Code::busy) return s;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return s;
}

int cmd_status(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) {
    if (args.size() != 2) { std::fprintf(err, "usage: core status ROOT\n"); return 2; }
    const std::string& root = args[1];
    if (!platform::directory_exists(root)) { std::fprintf(err, "nexus core status: root '%s' not found\n", root.c_str()); return 1; }
    record::CoreRecord rec; record::LoadInfo linfo;
    if (Status rs = record::load_snapshot(root, rec, &linfo, true); !rs.ok()) { std::fprintf(err, "nexus core status: record unreadable (%s)\n", rs.what.c_str()); return 1; }
    record::StorageStatus st; (void)record::inspect_storage(root, st);
    const std::string cur = read_link_id(root, "current"), fb = read_link_id(root, "fallback");
    const char* app_phase = !rec.rescue_reason.empty() || rec.last_good.id.empty() ? "rescue" : (rec.probation.active ? "probation" : "running");
    std::fprintf(out, "root=%s\nboot.current=%s (%s)\nboot.fallback=%s (%s)\nstorage.slots=%s active_slot=%d generation=%llu ballast_bytes=%llu\napp.phase=%s\napp.last_good=%s\n",
                 root.c_str(), cur.c_str(), boot_build_state(root, cur).c_str(), fb.c_str(), boot_build_state(root, fb).c_str(),
                 st.slots_present ? "ready" : "none", st.active_slot, static_cast<unsigned long long>(st.generation),
                 static_cast<unsigned long long>(st.ballast_size), app_phase, rec.last_good.id.empty() ? "(none)" : rec.last_good.id.c_str());
    std::fprintf(out, "app.good_ring=");
    if (rec.good_ring.empty()) std::fprintf(out, "(empty)");
    for (std::size_t i = 0; i < rec.good_ring.size(); ++i) std::fprintf(out, "%s%s", i == 0 ? "" : ",", rec.good_ring[i].id.c_str());
    std::fprintf(out, "\napp.probation=%s\n", rec.probation.active ? rec.probation.candidate.id.c_str() : "(none)");
    if (!rec.rescue_reason.empty())
        std::fprintf(out, "app.rescue_build=%s\napp.rescue_reason=%s\n", rec.rescue_build.empty() ? "(none)" : rec.rescue_build.c_str(), rec.rescue_reason.c_str());
    std::fprintf(out, "app.shun_count=%zu\n", rec.shun.size());
    for (const auto& s : rec.shun) std::fprintf(out, "  shun %s: %s\n", s.id.c_str(), s.reason.c_str());
    std::fprintf(out, "app.held=%zu handover_bytes=%zu next_frame_seq=%llu\n", rec.held_processes.size(), rec.handover.size(), static_cast<unsigned long long>(rec.next_frame_seq));
    return 0;
}

int cmd_logs(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) {
    if (args.size() < 2 || args.size() > 3) { std::fprintf(err, "usage: core logs ROOT [LINES]\n"); return 2; }
    const std::string& root = args[1];
    if (!platform::directory_exists(root)) { std::fprintf(err, "nexus core logs: root '%s' not found\n", root.c_str()); return 1; }
    std::size_t want_lines = 100;
    if (args.size() == 3) {
        char* end = nullptr; long n = std::strtol(args[2].c_str(), &end, 10);
        if (end == args[2].c_str() || *end != '\0' || n <= 0 || n > 10000) { std::fprintf(err, "nexus core logs: invalid line count '%s'\n", args[2].c_str()); return 2; }
        want_lines = static_cast<std::size_t>(n);
    }
    std::string log_text;
    Status ls = platform::read_file_tail(root + "/boot.log", std::size_t(4) << 20, log_text);
    if (ls.ok() && !log_text.empty()) {
        std::vector<std::string> lines;
        for (std::size_t pos = 0; pos < log_text.size();) {
            std::size_t nl = log_text.find('\n', pos);
            lines.push_back(nl == std::string::npos ? log_text.substr(pos) : log_text.substr(pos, nl - pos));
            if (nl == std::string::npos) break;
            pos = nl + 1;
        }
        for (std::size_t i = lines.size() > want_lines ? lines.size() - want_lines : 0; i < lines.size(); ++i) std::fprintf(out, "%s\n", lines[i].c_str());
    } else std::fprintf(out, "(no boot.log yet)\n");
    record::CoreRecord rec;
    if (record::load_snapshot(root, rec, nullptr, true).ok()) {
        if (!rec.rescue_reason.empty()) std::fprintf(out, "rescue_reason: %s (%s)\n", rec.rescue_reason.c_str(), rec.rescue_build.empty() ? "-" : rec.rescue_build.c_str());
        for (const auto& s : rec.shun) std::fprintf(out, "shun: %s (%s)\n", s.id.c_str(), s.reason.c_str());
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

int cmd_rollback(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) {
    if (args.size() < 2 || args.size() > 3) { std::fprintf(err, "usage: core rollback ROOT [BUILD_ID]\n"); return 2; }
    const std::string& root = args[1];
    FileRecordStore fs_store(root);
    const std::string req_target = args.size() == 3 ? args[2] : std::string();
    ManifestInfo mf{};
    if (!req_target.empty()) {
        if (!valid_build_id(req_target) || !fs_store.is_placed(req_target)) {
            std::fprintf(err, "nexus core rollback: build '%s' not placed under %s/apps/\n", req_target.c_str(), root.c_str());
            return 1;
        }
        Status vs = fs_store.read_manifest_info(req_target, mf);
        if (!vs.ok() || !(vs = fs_store.verify_placed_package(req_target, default_verifier())).ok())
            return cli_err(err, "nexus core rollback: verification failed", vs);
    }
    std::string chosen;
    Status s = update_record_locked(root, [&](record::CoreRecord& rec) -> Status {
        chosen = req_target;
        Status st;
        if (chosen.empty()) {
            if (rec.probation.active && !rec.last_good.id.empty()) {
                st = record::rollback_probation(rec, "cli rollback", 0);
                if (st.ok()) chosen = rec.last_good.id;
            } else if (rec.good_ring.size() >= 2 && rec.good_ring[0].id == rec.last_good.id) {
                chosen = rec.good_ring[1].id;
                if (!fs_store.is_placed(chosen)) { chosen.clear(); return {Code::not_found, 0, "target build missing on disk"}; }
                st = record::step_back_good_ring(rec, "cli rollback", 0);
            } else if (!rec.good_ring.empty()) chosen = rec.good_ring[0].id;
            else chosen = rec.last_good.id;
        } else {
            if (rec.probation.active) (void)record::rollback_probation(rec, "cli rollback superseded", 0);
            (void)record::unshun_build(rec, chosen);
            st = record::set_last_good(rec, {chosen, root + "/apps/" + chosen, mf.schema.major, mf.schema.minor, 0, 0});
        }
        if (!st.ok() || chosen.empty()) return !st.ok() ? st : Status{Code::not_found, 0, "empty good_ring"};
        rec.rescue_build.clear(); rec.rescue_reason.clear();
        return Status{};
    });
    if (s.ok() && !chosen.empty()) { std::fprintf(out, "rolled back to %s\n", chosen.c_str()); return 0; }
    if (req_target.empty()) {
        const std::string fb = read_link_id(root, "fallback");
        if (fb != "(none)" && boot_build_state(root, fb) == "good" && read_link_id(root, "current") != fb) {
            Status bs = platform::durable_replace(root + "/current", (fb + "\n").data(), fb.size() + 1);
            if (!bs.ok() && platform::is_no_space(bs)) {
                bool rel = false;
                if (record::release_ballast(root, &rel).ok() && rel) bs = platform::durable_replace(root + "/current", (fb + "\n").data(), fb.size() + 1);
            }
            if (bs.ok()) { std::fprintf(out, "rolled back boot current to fallback %s\n", fb.c_str()); return 0; }
        }
    }
    return cli_err(err, "nexus core rollback: no usable rollback target", s);
}

int cmd_last_good(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) {
    if (args.size() != 2) { std::fprintf(err, "usage: core last-good ROOT\n"); return 2; }
    const std::string& root = args[1];
    FileRecordStore fs_store(root);
    std::string chosen;
    Status s = update_record_locked(root, [&](record::CoreRecord& rec) -> Status {
        chosen.clear();
        auto usable = [&](const std::string& id) {
            return !id.empty() && !record::is_shunned(rec, id) && fs_store.is_placed(id) && fs_store.verify_placed_package(id, default_verifier()).ok();
        };
        if (usable(rec.last_good.id)) chosen = rec.last_good.id;
        else for (const auto& g : rec.good_ring) if (usable(g.id)) { chosen = g.id; break; }
        if (chosen.empty()) return {Code::not_found, 0, "no verified usable build in good_ring"};
        if (rec.probation.active) (void)record::rollback_probation(rec, "cli last-good recovery", 0);
        rec.rescue_build.clear(); rec.rescue_reason.clear();
        if (rec.last_good.id != chosen) {
            ManifestInfo mf{}; (void)fs_store.read_manifest_info(chosen, mf);
            return record::set_last_good(rec, {chosen, root + "/apps/" + chosen, mf.schema.major, mf.schema.minor, 0, 0});
        }
        return Status{};
    });
    if (!s.ok()) return cli_err(err, "nexus core last-good", s);
    std::fprintf(out, "last_good=%s\n", chosen.c_str());
    return 0;
}

int cmd_shun(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) {
    if (args.size() < 2) { std::fprintf(err, "usage: core shun ROOT [list | clear BUILD_ID | BUILD_ID [REASON]]\n"); return 2; }
    const std::string& root = args[1];
    if (args.size() == 2 || (args.size() == 3 && args[2] == "list")) {
        record::CoreRecord rec;
        Status s = record::load(root, rec, nullptr, true);
        if (!s.ok()) return cli_err(err, "nexus core shun: load failed", s);
        if (rec.shun.empty()) { std::fprintf(out, "(none)\n"); return 0; }
        for (const auto& e : rec.shun) std::fprintf(out, "%s %s\n", e.id.c_str(), e.reason.c_str());
        return 0;
    }
    if (args[2] == "clear") {
        if (args.size() != 4) { std::fprintf(err, "usage: core shun ROOT clear BUILD_ID\n"); return 2; }
        Status s = update_record_locked(root, [&](record::CoreRecord& rec) { return record::unshun_build(rec, args[3]); });
        if (!s.ok()) return cli_err(err, "nexus core shun clear", s);
        std::fprintf(out, "unshunned %s\n", args[3].c_str());
        return 0;
    }
    const std::string& id = args[2];
    if (!valid_build_id(id)) { std::fprintf(err, "nexus core shun: invalid build id '%s'\n", id.c_str()); return 2; }
    std::string reason = args.size() >= 4 ? args[3] : "cli shun";
    for (std::size_t i = 4; i < args.size(); ++i) reason += " " + args[i];
    Status s = update_record_locked(root, [&](record::CoreRecord& rec) {
        if (rec.probation.active && rec.probation.candidate.id == id) return record::rollback_probation(rec, reason, 0);
        if (rec.last_good.id == id) return record::step_back_good_ring(rec, reason, 0);
        return record::shun_build(rec, id, reason, 0);
    });
    if (!s.ok()) return cli_err(err, "nexus core shun", s);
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
        RecordHeldTable table(args[1]); std::string id;
        Status s = held::install(args[1], args[2], id, &table);
        if (!s.ok()) { std::fprintf(err, "nexus core install: %s\n", s.what.c_str()); return 1; }
        std::fprintf(out, "installed %s as current; it starts at the launcher's next start\n", id.c_str());
        return 0;
    }
    if (word == "boot" || word == "install" || word == "install-boot" || word == "mark-good" || word == "service") return boot::verb(args);
    std::fprintf(err, "usage: core <status|logs|rollback|last-good|shun|boot|install|install-boot|mark-good|service> ...\n");
    return 2;
}

int cli_main(int argc, char** argv, std::FILE* out, std::FILE* err) {
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
    return recovery_verb(args, out, err);
}

}  // namespace nexus::core::supervisor
