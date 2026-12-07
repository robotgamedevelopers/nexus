// nexus core CLI: boot verbs (origin-guarded install) plus plain recovery subcommands (`status`, `logs`, `rollback`,
// `last-good`, `shun`) usable both inside the bare rescue PTY shell and over ssh.
#include "supervisor/supervisor.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdlib>
#include <cstring>

#include "boot/boot.h"
#include "crypto/pq_sign.h"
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
    if (file_present(dir + "/refused")) return "refused";
    if (file_present(dir + "/good")) return "good";
    return file_present(dir + "/tried") ? "tried" : "unstarted";
}

bool parse_u64_cli(const std::string& s, std::uint64_t& out) { if (s.empty() || s.find_first_not_of("0123456789") != std::string::npos) return false; errno = 0; char* end = nullptr; unsigned long long v = std::strtoull(s.c_str(), &end, 10); if (errno == ERANGE || end == nullptr || *end != '\0') return false; out = static_cast<std::uint64_t>(v); return true; }

Status ensure_parent_dirs(const std::string& path) {
    for (std::size_t i = 1; i < path.size(); ++i) {
        if (path[i] != '/' && path[i] != '\\') continue;
        if (i == 2 && path[1] == ':') continue;
        const std::string sub = path.substr(0, i);
        if (!platform::directory_exists(sub)) { if (Status s = platform::durable_make_directory(sub); !s.ok()) return s; }
    }
    return Status{};
}

class RecordHeldTable : public held::HeldTable {
public: explicit RecordHeldTable(std::string root) : root_(std::move(root)) {}
    Status load(held::HeldSnapshot& out) override {
        out = held::HeldSnapshot{}; record::CoreRecord rec;
        if (Status s = record::load_snapshot(root_, rec, nullptr, true); !s.ok()) return s;
        for (const auto& hp : rec.held_processes) {
            held::HeldRecord r; r.id = std::strtoull(hp.id.c_str(), nullptr, 10);
            r.core_epoch = hp.generation; r.pid = hp.pid; r.kind = hp.kind;
            r.state = hp.pid > 0 ? held::State::running : held::State::lost;
            if (r.id >= out.next_id) out.next_id = r.id + 1;
            if (hp.generation > out.last_core_epoch) out.last_core_epoch = hp.generation;
            out.records.push_back(std::move(r));
        }
        return Status{};
    }
    Status save_meta(held::HeldId, held::Epoch) override { return Status{}; }
    Status upsert(const held::HeldRecord&) override { return Status{}; }
    Status remove(held::HeldId) override { return Status{}; }
private: std::string root_;
};

int cli_err(std::FILE* err, const char* what, const Status& s) { std::fprintf(err, "%s (%s)\n", what, s.what.c_str()); return 1; }
Status save_with_reserve(const std::string& root, const record::CoreRecord& rec) {
    platform::EmergencyFdReserve reserve; (void)reserve.reserve(8);
    record::WriteOptions wopts; wopts.fd_reserve = &reserve;
    return record::save(root, rec, wopts);
}

int cmd_status(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) {
    if (args.size() != 2) { std::fprintf(err, "usage: core status ROOT\n"); return 2; }
    const std::string& root = args[1];
    if (!platform::directory_exists(root)) { std::fprintf(err, "nexus core status: root '%s' not found\n", root.c_str()); return 1; }
    record::CoreRecord rec; record::LoadInfo linfo;
    if (Status rs = record::load_snapshot(root, rec, &linfo, true); !rs.ok()) return cli_err(err, "nexus core status: record unreadable", rs);
    record::StorageStatus st; (void)record::inspect_storage(root, st);
    const std::string cur = read_link_id(root, "current"), fb = read_link_id(root, "fallback");
    const char* app_phase = !rec.rescue_reason.empty() || rec.last_good.id.empty() ? "rescue" : (rec.probation.active ? "probation" : "running");
    std::fprintf(out, "root=%s\nboot.current=%s (%s)\nboot.fallback=%s (%s)\nstorage.slots=%s active_slot=%d generation=%llu ballast_bytes=%llu\napp.phase=%s\napp.last_good=%s\napp.good_ring=",
                 root.c_str(), cur.c_str(), boot_build_state(root, cur).c_str(), fb.c_str(), boot_build_state(root, fb).c_str(),
                 st.slots_present ? "ready" : "none", st.active_slot, static_cast<unsigned long long>(st.generation),
                 static_cast<unsigned long long>(st.ballast_size), app_phase, rec.last_good.id.empty() ? "(none)" : rec.last_good.id.c_str());
    if (rec.good_ring.empty()) std::fprintf(out, "(empty)");
    for (std::size_t i = 0; i < rec.good_ring.size(); ++i) std::fprintf(out, "%s%s", i == 0 ? "" : ",", rec.good_ring[i].id.c_str());
    std::fprintf(out, "\napp.probation=%s\n", rec.probation.active ? rec.probation.candidate.id.c_str() : "(none)");
    if (!rec.rescue_reason.empty()) std::fprintf(out, "app.rescue_build=%s\napp.rescue_reason=%s\n", rec.rescue_build.empty() ? "(none)" : rec.rescue_build.c_str(), rec.rescue_reason.c_str());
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
    std::string log_text; Status ls = platform::read_file(root + "/boot.log", std::size_t(4) << 20, log_text);
    if (ls.code == Code::too_long) std::fprintf(out, "(boot.log > 4 MiB; inspect directly on disk)\n");
    else if (ls.ok() && !log_text.empty()) {
        std::vector<std::string> lines; std::size_t pos = 0;
        while (pos < log_text.size()) {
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
    const std::string& root = args[1]; record::CoreRecord rec; record::LoadInfo linfo;
    Status s = record::load(root, rec, &linfo, true);
    if (!s.ok()) return cli_err(err, "nexus core rollback: load failed", s);
    FileRecordStore fs_store(root); std::string target = args.size() == 3 ? args[2] : std::string();
    if (target.empty()) {
        if (rec.probation.active && !rec.last_good.id.empty()) { s = record::rollback_probation(rec, "cli rollback", 0); if (s.ok()) target = rec.last_good.id; }
        else if (rec.good_ring.size() >= 2 && rec.good_ring[0].id == rec.last_good.id) {
            target = rec.good_ring[1].id;
            if (!fs_store.is_placed(target)) { s = {Code::not_found, 0, "target build " + target + " missing on disk"}; target.clear(); }
            else s = record::step_back_good_ring(rec, "cli rollback", 0);
        } else target = !rec.good_ring.empty() ? rec.good_ring[0].id : rec.last_good.id;
    } else {
        if (!valid_build_id(target) || !fs_store.is_placed(target)) { std::fprintf(err, "nexus core rollback: build '%s' not placed under %s/apps/\n", target.c_str(), root.c_str()); return 1; }
        ManifestInfo mf;
        if (!(s = fs_store.read_manifest_info(target, mf)).ok() || !(s = fs_store.verify_placed_package(target, default_verifier())).ok()) return cli_err(err, "nexus core rollback: verification failed", s);
        if (rec.probation.active) (void)record::rollback_probation(rec, "cli rollback superseded", 0);
        (void)record::unshun_build(rec, target);
        s = record::set_last_good(rec, {target, root + "/apps/" + target, mf.schema.major, mf.schema.minor, 0, 0});
    }
    if (!s.ok() || target.empty()) {
        const std::string fb = read_link_id(root, "fallback");
        if (fb != "(none)" && boot_build_state(root, fb) == "good" && read_link_id(root, "current") != fb) {
            Status bs = platform::durable_replace(root + "/current", (fb + "\n").data(), fb.size() + 1);
            if (!bs.ok() && platform::is_no_space(bs)) { bool rel = false; if (record::release_ballast(root, &rel).ok() && rel) bs = platform::durable_replace(root + "/current", (fb + "\n").data(), fb.size() + 1); }
            if (bs.ok()) { std::fprintf(out, "rolled back boot current to fallback %s\n", fb.c_str()); return 0; }
        }
        std::fprintf(err, "nexus core rollback: no usable rollback target (%s)\n", s.ok() ? "empty good_ring" : s.what.c_str());
        return 1;
    }
    rec.rescue_build.clear(); rec.rescue_reason.clear();
    if (!(s = save_with_reserve(root, rec)).ok()) return cli_err(err, "nexus core rollback: save failed", s);
    std::fprintf(out, "rolled back to %s\n", target.c_str());
    return 0;
}

int cmd_last_good(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) {
    if (args.size() != 2) { std::fprintf(err, "usage: core last-good ROOT\n"); return 2; }
    const std::string& root = args[1]; record::CoreRecord rec;
    if (Status s = record::load(root, rec, nullptr, true); !s.ok()) return cli_err(err, "nexus core last-good: load failed", s);
    FileRecordStore fs_store(root); std::string chosen;
    auto usable = [&](const std::string& id) { return !id.empty() && !record::is_shunned(rec, id) && fs_store.is_placed(id) && fs_store.verify_placed_package(id, default_verifier()).ok(); };
    if (usable(rec.last_good.id)) chosen = rec.last_good.id;
    else for (const auto& g : rec.good_ring) if (usable(g.id)) { chosen = g.id; break; }
    if (chosen.empty()) { std::fprintf(err, "nexus core last-good: no verified usable build in good_ring\n"); return 1; }
    if (rec.probation.active) (void)record::rollback_probation(rec, "cli last-good recovery", 0);
    rec.rescue_build.clear(); rec.rescue_reason.clear();
    if (rec.last_good.id != chosen) { ManifestInfo mf{}; (void)fs_store.read_manifest_info(chosen, mf); (void)record::set_last_good(rec, {chosen, root + "/apps/" + chosen, mf.schema.major, mf.schema.minor, 0, 0}); }
    if (Status s = save_with_reserve(root, rec); !s.ok()) return cli_err(err, "nexus core last-good: save failed", s);
    std::fprintf(out, "last_good=%s\n", chosen.c_str());
    return 0;
}

int cmd_shun(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) {
    if (args.size() < 2) { std::fprintf(err, "usage: core shun ROOT [list | clear BUILD_ID | BUILD_ID [REASON]]\n"); return 2; }
    const std::string& root = args[1];
    if (args.size() == 2 || (args.size() == 3 && args[2] == "list")) {
        record::CoreRecord rec; Status s = record::load_snapshot(root, rec, nullptr, true);
        if (!s.ok()) return cli_err(err, "nexus core shun: load failed", s);
        if (rec.shun.empty()) { std::fprintf(out, "(none)\n"); return 0; }
        for (const auto& e : rec.shun) std::fprintf(out, "%s %s\n", e.id.c_str(), e.reason.c_str());
        return 0;
    }
    record::CoreRecord rec; Status s = record::load(root, rec, nullptr, true);
    if (!s.ok()) return cli_err(err, "nexus core shun: load failed", s);
    if (args[2] == "clear") {
        if (args.size() != 4) { std::fprintf(err, "usage: core shun ROOT clear BUILD_ID\n"); return 2; }
        if (!(s = record::unshun_build(rec, args[3])).ok() || !(s = save_with_reserve(root, rec)).ok()) return cli_err(err, "nexus core shun clear", s);
        std::fprintf(out, "unshunned %s\n", args[3].c_str()); return 0;
    }
    const std::string& id = args[2];
    if (!valid_build_id(id)) { std::fprintf(err, "nexus core shun: invalid build id '%s'\n", id.c_str()); return 2; }
    std::string reason = args.size() >= 4 ? args[3] : "cli shun";
    for (std::size_t i = 4; i < args.size(); ++i) reason += " " + args[i];
    if (rec.probation.active && rec.probation.candidate.id == id) s = record::rollback_probation(rec, reason, 0);
    else if (rec.last_good.id == id) s = record::step_back_good_ring(rec, reason, 0);
    else s = record::shun_build(rec, id, reason, 0);
    if (!s.ok() || !(s = save_with_reserve(root, rec)).ok()) return cli_err(err, "nexus core shun", s);
    std::fprintf(out, "shunned %s\n", id.c_str()); return 0;
}

Status sign_with_seeds(const std::string& root, const std::string& spec, AppPackage& pkg) {
    const std::size_t c1 = spec.find(':'), c2 = c1 == std::string::npos ? std::string::npos : spec.find(':', c1 + 1);
    if (c1 == std::string::npos || c2 == std::string::npos || c1 == 0) return {Code::invalid, 0, "sign-seeds expects KEY_ID:ED32_HEX:PQ32_HEX"};
    crypto::Bytes ed_b, pq_b;
    if (!crypto::hex_to_bytes(spec.substr(c1 + 1, c2 - c1 - 1), ed_b) || ed_b.size() != 32 ||
        !crypto::hex_to_bytes(spec.substr(c2 + 1), pq_b) || pq_b.size() != 32) return {Code::invalid, 0, "sign-seeds requires 32-byte hex seeds"};
    std::array<std::uint8_t, 32> ed_seed{}, pq_seed{};
    std::memcpy(ed_seed.data(), ed_b.data(), 32); std::memcpy(pq_seed.data(), pq_b.data(), 32);
    std::array<std::uint8_t, crypto::kEd25519PublicKeyBytes> ed_pk{}; std::array<std::uint8_t, crypto::kEd25519SecretKeyBytes> ed_sk{};
    crypto::Bytes pq_pk, pq_sk;
    crypto::ed25519_keypair_from_seed(ed_seed, ed_pk, ed_sk);
    if (Status s = crypto::mldsa65_keypair_from_seed(pq_seed, pq_pk, pq_sk); !s.ok()) return s;
    const std::string key_id = spec.substr(0, c1);
    if (!file_present(root + "/trusted_keys")) {
        const std::string tk = key_id + " " + crypto::bytes_to_hex(ed_pk.data(), ed_pk.size()) + " " + crypto::bytes_to_hex(pq_pk.data(), pq_pk.size()) + "\n";
        if (Status s = platform::durable_make_directory(root); !s.ok()) return s;
        if (Status s = platform::durable_replace(root + "/trusted_keys", tk.data(), tk.size());
        !s.ok()) return s;
    }
    const std::string hash = hash_package(pkg);
    const auto sh = crypto::sha256(pkg.server_bytes);
    const auto payload = crypto::build_app_signing_payload(hash, pkg.schema.major, pkg.schema.minor, pkg.min_readable_state_epoch, pkg.current_state_epoch, sh, sh);
    return crypto::sign_app_signature(key_id, payload, ed_sk, pq_sk, pkg.signature);
}

std::string resolve_home_dir() {
    std::string home; (void)(platform::environment_value("HOME", home) || platform::environment_value("USERPROFILE", home)); return home;
}
std::string resolve_core_root(std::string root, const std::string& home) {
    if (root.empty() && (!platform::environment_value("NEXUS_CORE_HOME", root) || root.empty()) && !home.empty()) root = home + "/.nexus/core";
    return root;
}
std::string boot_binary_path(const std::string& root) {
#if defined(_WIN32)
    return root + "/boot.exe";
#else
    return root + "/boot";
#endif
}
int place_app_impl(const std::string& root, const std::string& app_lib, const std::string& app_sig, const std::string& sign_seeds,
                   SchemaVersion schema, std::uint64_t min_epoch, std::uint64_t cur_epoch, bool activate, std::string& out_id, std::FILE* err) {
    AppPackage pkg; pkg.schema = schema; pkg.min_readable_state_epoch = min_epoch; pkg.current_state_epoch = cur_epoch; pkg.signature = app_sig;
    if (Status s = platform::read_file(app_lib, std::size_t(256) << 20, pkg.server_bytes);
    !s.ok()) return cli_err(err, "nexus core place-app: read app", s);
    pkg.window_bytes = pkg.server_bytes;
    if (!sign_seeds.empty()) { if (Status s = sign_with_seeds(root, sign_seeds, pkg); !s.ok()) return cli_err(err, "nexus core place-app: sign app", s); }
    FileRecordStore fs_store(root);
    if (Status s = fs_store.init_survival(); !s.ok()) return cli_err(err, "nexus core place-app: init_survival", s);
    if (Status s = place_application(root, fs_store, default_verifier(), pkg, out_id);
    !s.ok()) return cli_err(err, "nexus core place-app", s);
    SupervisorRecord srec;
    if (Status s = fs_store.load(srec); !s.ok()) return cli_err(err, "nexus core place-app: load record", s);
    if (srec.last_good.empty() || activate) {
        srec.last_good = out_id;
        srec.good_ring.erase(std::remove(srec.good_ring.begin(), srec.good_ring.end(), out_id), srec.good_ring.end());
        srec.good_ring.insert(srec.good_ring.begin(), out_id);
        if (srec.good_ring.size() > kMaxGoodRing) srec.good_ring.resize(kMaxGoodRing);
        if (Status s = fs_store.save(srec); !s.ok()) return cli_err(err, "nexus core place-app: save record", s);
    }
    return 0;
}
int service_config_impl(const std::string& root, const std::string& home, std::string svc_kind, std::string svc_path,
                        bool write_default, std::FILE* out, std::FILE* err, bool quiet) {
    if (svc_kind.empty()) {
#if defined(__APPLE__)
        svc_kind = "launchd";
#else
        svc_kind = "systemd";
#endif
    }
    if (svc_kind != "launchd" && svc_kind != "systemd") { std::fprintf(err, "nexus core service-config: kind must be launchd or systemd\n"); return 2; }
    if (write_default && svc_path.empty()) {
        if (home.empty()) { std::fprintf(err, "nexus core service-config: HOME required for --write\n"); return 1; }
        if (svc_kind == "launchd") svc_path = home + "/Library/LaunchAgents/" + boot::launchd_label + ".plist";
        else { std::string xdg; (void)platform::environment_value("XDG_CONFIG_HOME", xdg); svc_path = (xdg.empty() ? home + "/.config" : xdg) + "/systemd/user/" + boot::systemd_unit; }
    }
    std::string text;
    if (Status s = boot::service_text(svc_kind == "launchd" ? boot::Service::launchd : boot::Service::systemd, boot_binary_path(root), root, text);
    !s.ok()) return cli_err(err, "nexus core service-config", s);
    if (svc_path.empty()) { std::fwrite(text.data(), 1, text.size(), out); return 0; }
    if (Status s = ensure_parent_dirs(svc_path); !s.ok()) return cli_err(err, "nexus core service-config: mkdir", s);
    if (Status s = platform::durable_replace(svc_path, text.data(), text.size());
    !s.ok()) return cli_err(err, "nexus core service-config: write", s);
    if (!quiet) std::fprintf(out, "%s\n", svc_path.c_str());
    return 0;
}

int cmd_install(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) {
    if (args.size() == 2 && args[1].rfind("--", 0) != 0) { std::fprintf(err, "usage: core install [ROOT EXECUTABLE | --root DIR ...]\n"); return 2; }
    if (args.size() == 3 && args[1].rfind("--", 0) != 0 && args[2].rfind("--", 0) != 0) {
        RecordHeldTable table(args[1]); std::string id;
        if (Status s = ensure_parent_dirs(args[1]); !s.ok()) return cli_err(err, "nexus core install", s);
        if (Status s = held::install(args[1], args[2], id, &table); !s.ok()) return cli_err(err, "nexus core install", s);
        std::fprintf(out, "installed %s as current; it starts at the launcher's next start\n", id.c_str()); return 0;
    }
    std::string home = resolve_home_dir(), root, exe, app_lib, app_sig, sign_seeds, svc_kind, svc_path;
    bool force_boot = false, write_svc = false;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i]; auto next = [&](std::string& dst) { if (i + 1 >= args.size()) return false; dst = args[++i]; return true; };
        if (a == "--root" && next(root)) {} else if (a == "--executable" && next(exe)) {} else if (a == "--app" && next(app_lib)) {}
        else if (a == "--signature" && next(app_sig)) {} else if (a == "--sign-seeds" && next(sign_seeds)) {}
        else if (a == "--install-boot") force_boot = true; else if (a == "--write-service") write_svc = true;
        else if (a == "--service" && i + 2 < args.size()) { svc_kind = args[++i]; svc_path = args[++i]; }
        else { std::fprintf(err, "usage: core install [--root DIR] [--executable EXE] [--install-boot] [--app LIB] [--signature SIG|--sign-seeds ID:ED:PQ] [--service launchd|systemd PATH|--write-service]\n"); return 2; }
    }
    root = resolve_core_root(root, home);
    if (root.empty()) { std::fprintf(err, "nexus core install: cannot resolve root (set NEXUS_CORE_HOME or --root)\n"); return 1; }
    if (exe.empty()) { if (Status s = platform::self_path(exe); !s.ok()) return cli_err(err, "nexus core install: self_path", s); }
    RecordHeldTable table(root);
    if (Status s = held::check_live_install_origin(root, &table); !s.ok()) { std::fprintf(err, "nexus core install: %s\n", s.what.c_str()); return 1; }
    if (Status s = ensure_parent_dirs(root + "/x"); !s.ok()) return cli_err(err, "nexus core install: mkdir", s);
    if (force_boot || !file_present(boot_binary_path(root))) {
        if (Status s = boot::install_boot(root, exe); !s.ok()) return cli_err(err, "nexus core install: install_boot", s);
    }
    std::string core_id, app_id;
    if (Status s = boot::install(root, exe, core_id); !s.ok()) {
        if (s.code == Code::exists && (!app_lib.empty() || write_svc || !svc_path.empty())) core_id = read_link_id(root, "current");
        else return cli_err(err, "nexus core install", s);
    }
    if (!app_lib.empty()) { if (int rc = place_app_impl(root, app_lib, app_sig, sign_seeds, {1, 0}, 0, 1, false, app_id, err); rc != 0) return rc; }
    if (write_svc || !svc_path.empty()) { if (int rc = service_config_impl(root, home, svc_kind, svc_path, write_svc, out, err, true); rc != 0) return rc; }
    std::fprintf(out, "installed %s as current; it starts at the launcher's next start\n", core_id.c_str());
    return 0;
}

int cmd_place_app(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) {
    std::string home = resolve_home_dir(), root, app_lib, app_sig, sign_seeds;
    SchemaVersion schema{1, 0}; std::uint64_t min_ep = 0, cur_ep = 1; bool activate = false;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i]; auto next = [&](std::string& dst) { if (i + 1 >= args.size()) return false; dst = args[++i]; return true; };
        if (a == "--root" && next(root)) {} else if (a == "--app" && next(app_lib)) {}
        else if (a == "--signature" && next(app_sig)) {} else if (a == "--sign-seeds" && next(sign_seeds)) {}
        else if (a == "--activate") activate = true;
        else if (a == "--state-epoch" && i + 2 < args.size()) {
            if (!parse_u64_cli(args[++i], min_ep) || !parse_u64_cli(args[++i], cur_ep)) { std::fprintf(err, "nexus core place-app: bad --state-epoch\n"); return 2; }
        } else { std::fprintf(err, "usage: core place-app [--root DIR] --app LIB [--signature SIG|--sign-seeds ID:ED:PQ] [--state-epoch MIN CUR] [--activate]\n"); return 2; }
    }
    root = resolve_core_root(root, home);
    if (root.empty() || app_lib.empty()) { std::fprintf(err, "nexus core place-app: --app and root required\n"); return 2; }
    RecordHeldTable table(root);
    if (Status s = held::check_live_install_origin(root, &table); !s.ok()) { std::fprintf(err, "nexus core place-app: %s\n", s.what.c_str()); return 1; }
    std::string app_id;
    if (int rc = place_app_impl(root, app_lib, app_sig, sign_seeds, schema, min_ep, cur_ep, activate, app_id, err); rc != 0) return rc;
    std::fprintf(out, "%s\n", app_id.c_str());
    return 0;
}

int cmd_service_config(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) {
    std::string home = resolve_home_dir(), root, kind, out_path; bool write_def = false;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i]; auto next = [&](std::string& dst) { if (i + 1 >= args.size()) return false; dst = args[++i]; return true; };
        if (a == "--root" && next(root)) {} else if (a == "--kind" && next(kind)) {}
        else if (a == "--output" && next(out_path)) {} else if (a == "--write") write_def = true;
        else { std::fprintf(err, "usage: core service-config [--root DIR] [--kind launchd|systemd] [--output PATH|--write]\n"); return 2; }
    }
    root = resolve_core_root(root, home);
    if (root.empty()) { std::fprintf(err, "nexus core service-config: cannot resolve root\n"); return 1; }
    return service_config_impl(root, home, kind, out_path, write_def, out, err, false);
}

}  // namespace

int recovery_verb(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) {
    const std::string word = args.empty() ? std::string() : args[0];
    if (word == "status") return cmd_status(args, out, err);
    if (word == "logs") return cmd_logs(args, out, err);
    if (word == "rollback") return cmd_rollback(args, out, err);
    if (word == "last-good") return cmd_last_good(args, out, err);
    if (word == "shun") return cmd_shun(args, out, err);
    if (word == "install") return cmd_install(args, out, err);
    if (word == "place-app") return cmd_place_app(args, out, err);
    if (word == "service-config") return cmd_service_config(args, out, err);
    if (word == "boot" || word == "install-boot" || word == "mark-good" || word == "service") return boot::verb(args);
    std::fprintf(err, "usage: core <status|logs|rollback|last-good|shun|boot|install|place-app|service-config|install-boot|mark-good|service> ...\n");
    return 2;
}

int cli_main(int argc, char** argv, std::FILE* out, std::FILE* err) {
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
    return recovery_verb(args, out, err);
}

}  // namespace nexus::core::supervisor
