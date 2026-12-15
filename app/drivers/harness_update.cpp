#include "harness_update.h"

#include "json.h"

#include <algorithm>
#include <cctype>

namespace nexus::app::drivers {

namespace {

bool parse_uint_part(std::string_view sv, std::uint64_t& out) {
    if (sv.empty() || sv.size() > 16) return false;
    out = 0;
    for (unsigned char c : sv) {
        if (!std::isdigit(c)) return false;
        out = out * 10u + static_cast<std::uint64_t>(c - '0');
    }
    return true;
}

bool valid_version_token(std::string_view ver) {
    if (ver.empty() || ver.size() > 128) return false;
    for (unsigned char c : ver) {
        if (c < 0x20u || c == 0x7fu || std::isspace(c) || c == '/' || c == '\\') return false;
    }
    if (ver.find("..") != std::string_view::npos) return false;
    std::uint64_t maj = 0, min = 0, pat = 0;
    return parse_semver(ver, maj, min, pat);
}

} // namespace

bool parse_semver(std::string_view text, std::uint64_t& maj, std::uint64_t& min, std::uint64_t& pat) {
    if (!text.empty() && (text.front() == 'v' || text.front() == 'V')) text.remove_prefix(1);
    const std::size_t sp = text.find_first_of(" -+");
    if (sp != std::string_view::npos) text = text.substr(0, sp);
    const std::size_t d1 = text.find('.');
    if (d1 == std::string_view::npos) return false;
    const std::size_t d2 = text.find('.', d1 + 1);
    if (d2 == std::string_view::npos) return false;
    return parse_uint_part(text.substr(0, d1), maj) &&
           parse_uint_part(text.substr(d1 + 1, d2 - d1 - 1), min) &&
           parse_uint_part(text.substr(d2 + 1), pat);
}

int compare_semver(std::string_view a, std::string_view b) {
    std::uint64_t am = 0, an = 0, ap = 0, bm = 0, bn = 0, bp = 0;
    if (!parse_semver(a, am, an, ap) || !parse_semver(b, bm, bn, bp)) {
        return a == b ? 0 : (a < b ? -1 : 1);
    }
    if (am != bm) return am < bm ? -1 : 1;
    if (an != bn) return an < bn ? -1 : 1;
    if (ap != bp) return ap < bp ? -1 : 1;
    return 0;
}

std::vector<HarnessMeta> HarnessUpdaterEngine::default_metas() {
    return {
        {"claude", true, "claude-code-releases"},
        {"codex", true, "openai-codex-releases"},
        {"antigravity", true, "antigravity-releases"},
        {"grok", true, "xai-grok-releases"},
        {"muse", false, "meta-muse-updater"},
    };
}

HarnessUpdaterEngine::HarnessUpdaterEngine(std::vector<HarnessMeta> specs) {
    for (auto& sp : specs) {
        metas_.emplace(sp.harness, std::move(sp));
    }
}

void HarnessUpdaterEngine::use(const std::string& harness, const std::string& program,
                               const std::string& installed_version) {
    auto& b = books_[harness];
    b.harness = harness;
    b.program = program;
    if (!installed_version.empty()) {
        if (!b.installed_version.empty() && b.installed_version != installed_version) {
            b.held_version.clear(); // Manual / outside upgrade lifts held version.
        }
        b.installed_version = installed_version;
    }
}

bool HarnessUpdaterEngine::is_used(const std::string& harness) const {
    return books_.find(harness) != books_.end();
}

void HarnessUpdaterEngine::refused_start_too_old(const std::string& harness) {
    auto it = books_.find(harness);
    if (it == books_.end()) return;
    if (it->second.too_old_seen_version != it->second.installed_version || it->second.installed_version.empty()) {
        it->second.too_old = true;
    }
}

bool HarnessUpdaterEngine::version_installable(const UpdateBook& b, const std::string& ver,
                                               const UpdatePolicy& policy) const {
    if (!valid_version_token(ver)) return false;
    if (b.refused_versions.find(ver) != b.refused_versions.end()) return false;
    if (auto pin = policy.pins.find(b.harness); pin != policy.pins.end() && !pin->second.empty()) {
        return false; // Pinned harness never upgrades automatically.
    }
    if (!b.held_version.empty() && b.held_version == b.installed_version) {
        return false;
    }
    if (!b.installed_version.empty() && compare_semver(ver, b.installed_version) <= 0) {
        return false;
    }
    if (auto ceil = policy.ceilings.find(b.harness); ceil != policy.ceilings.end() && !ceil->second.empty()) {
        if (compare_semver(ver, ceil->second) > 0) return false;
    }
    return true;
}

UpdateStep HarnessUpdaterEngine::plan_next(const std::string& harness, std::uint64_t now_ms,
                                           const UpdatePolicy& policy, bool quiet) {
    auto bit = books_.find(harness);
    if (bit == books_.end()) return {}; // Unused harness: never fetched or updated.
    UpdateBook& b = bit->second;
    if (b.phase != UpdatePhase::Idle && b.phase != UpdatePhase::WaitingQuiet) return {};

    if (auto pin = policy.pins.find(harness); pin != policy.pins.end() && !pin->second.empty()) {
        return {};
    }

    const auto mit = metas_.find(harness);
    const bool can_check = (mit == metas_.end()) ? true : mit->second.can_check;
    if (!can_check) {
        if (auto ceil = policy.ceilings.find(harness); ceil != policy.ceilings.end() && !ceil->second.empty()) {
            return {}; // Uncheckable installer cannot guarantee ceiling adherence.
        }
    }

    if (!b.target_version.empty() && version_installable(b, b.target_version, policy)) {
        if (quiet) {
            return UpdateStep{UpdateStep::Kind::Install, b.target_version};
        }
        b.phase = UpdatePhase::WaitingQuiet;
        return {};
    }

    const bool timer_due = (policy.every_ms > 0) &&
                           (b.never_checked || (now_ms >= b.last_check_ms &&
                                                (now_ms - b.last_check_ms) >= policy.every_ms));
    if (b.too_old || timer_due) {
        if (can_check || quiet) {
            return UpdateStep{UpdateStep::Kind::Check, {}};
        }
    }
    return {};
}

Status HarnessUpdaterEngine::record_check(const std::string& harness, std::uint64_t now_ms,
                                          const std::string& latest_version, const UpdatePolicy& policy) {
    auto bit = books_.find(harness);
    if (bit == books_.end()) return Status::refused("harness '" + harness + "' is not registered in use");
    UpdateBook& b = bit->second;
    b.last_check_ms = now_ms;
    b.never_checked = false;
    if (b.too_old) {
        b.too_old = false;
        b.too_old_seen_version = b.installed_version;
    }
    if (!latest_version.empty() && !valid_version_token(latest_version)) {
        b.target_version.clear();
        b.phase = UpdatePhase::Idle;
        return Status::refused("latest " + harness + " version '" + latest_version + "' is not a valid semver");
    }
    b.latest_version = latest_version;

    if (auto ceil = policy.ceilings.find(harness); ceil != policy.ceilings.end() && !ceil->second.empty()) {
        if (!latest_version.empty() && compare_semver(latest_version, ceil->second) > 0) {
            b.target_version.clear();
            b.phase = UpdatePhase::Idle;
            return Status::refused("latest " + harness + " version " + latest_version +
                                   " exceeds declared ceiling " + ceil->second);
        }
    }
    if (version_installable(b, latest_version, policy)) {
        b.target_version = latest_version;
        b.phase = UpdatePhase::WaitingQuiet;
    } else {
        b.target_version.clear();
        b.phase = UpdatePhase::Idle;
    }
    return Status::ok();
}

UpdateResult HarnessUpdaterEngine::apply_verified_update(const std::string& harness, std::uint64_t now_ms,
                                                         const std::string& target_version,
                                                         const HybridTrustedKeys& keys,
                                                         const UpdatePolicy& policy, bool quiet,
                                                         const UpdatePorts& ports) {
    UpdateResult res;
    auto bit = books_.find(harness);
    if (bit == books_.end()) {
        res.end = UpdateResult::End::Failed;
        res.why = "harness not active in any configured AI";
        return res;
    }
    UpdateBook& b = bit->second;
    res.from_version = b.installed_version;
    res.to_version = target_version;

    if (!quiet) {
        b.phase = UpdatePhase::WaitingQuiet;
        res.end = UpdateResult::End::Nothing;
        res.why = "waiting for turn boundary (session active)";
        return res;
    }
    if (auto pin = policy.pins.find(harness); pin != policy.pins.end() && !pin->second.empty()) {
        res.end = UpdateResult::End::Kept;
        res.why = "harness pinned to " + pin->second;
        b.phase = UpdatePhase::Idle;
        return res;
    }
    if (!valid_version_token(target_version)) {
        res.end = UpdateResult::End::RefusedSignature;
        res.why = "invalid target version '" + target_version + "'";
        b.phase = UpdatePhase::Idle;
        b.target_version.clear();
        return res;
    }
    if (auto ceil = policy.ceilings.find(harness); ceil != policy.ceilings.end() && !ceil->second.empty()) {
        if (compare_semver(target_version, ceil->second) > 0) {
            res.end = UpdateResult::End::RefusedSignature;
            res.why = "target " + target_version + " exceeds declared ceiling " + ceil->second;
            b.phase = UpdatePhase::Idle;
            b.target_version.clear();
            return res;
        }
    }
    if (!b.held_version.empty() && b.held_version == b.installed_version) {
        res.end = UpdateResult::End::Kept;
        res.why = "harness held at " + b.held_version + " after uncheckable rollback";
        b.phase = UpdatePhase::Idle;
        return res;
    }
    if (!b.installed_version.empty() && compare_semver(target_version, b.installed_version) <= 0) {
        res.end = UpdateResult::End::Kept;
        res.why = "target version " + target_version + " is not newer than installed " + b.installed_version;
        b.phase = UpdatePhase::Idle;
        return res;
    }
    if (b.refused_versions.find(target_version) != b.refused_versions.end()) {
        res.end = UpdateResult::End::Kept;
        res.why = "version " + target_version + " previously failed canary (BrokenOnce)";
        b.phase = UpdatePhase::Idle;
        return res;
    }

    if (!ports.fetch_release || !ports.stage_backup_and_relink || !ports.restore_backup || !ports.run_canary) {
        res.end = UpdateResult::End::Failed;
        res.why = "update ports incomplete";
        b.phase = UpdatePhase::Idle;
        return res;
    }

    Bytes candidate_bin;
    SignedReleaseManifest manifest;
    Status fs = ports.fetch_release(harness, target_version, candidate_bin, manifest);
    if (!fs.is_ok()) {
        res.end = UpdateResult::End::Failed;
        res.why = fs.message();
        b.phase = UpdatePhase::Idle;
        return res;
    }
    if (manifest.harness != harness || manifest.version != target_version) {
        res.end = UpdateResult::End::RefusedSignature;
        res.why = "release manifest harness/version mismatch (" + manifest.harness + "@" + manifest.version + ")";
        b.phase = UpdatePhase::Idle;
        return res;
    }

    // Strict post-quantum hybrid verification BEFORE touching disk binaries or active symlink.
    Status vs = verify_hybrid_release(manifest, ByteSpan(candidate_bin), keys);
    if (!vs.is_ok()) {
        res.end = UpdateResult::End::RefusedSignature;
        res.why = vs.message();
        b.phase = UpdatePhase::Idle;
        b.target_version.clear();
        return res;
    }

    b.phase = UpdatePhase::Updating;
    b.keep_version = b.installed_version;
    std::string kept_backup;
    Status ss = ports.stage_backup_and_relink(harness, b.program, b.installed_version, target_version,
                                              ByteSpan(candidate_bin), kept_backup);
    if (!ss.is_ok()) {
        res.end = UpdateResult::End::Failed;
        res.why = ss.message();
        b.phase = UpdatePhase::Idle;
        return res;
    }

    b.phase = UpdatePhase::Canary;
    std::vector<CanaryAiResult> ais;
    Status cs = ports.run_canary(harness, b.program, ais);
    bool canary_ok = cs.is_ok();
    std::string failed_ai;
    if (canary_ok) {
        for (const auto& a : ais) {
            if (!a.ready) {
                canary_ok = false;
                failed_ai = a.ai_name + ": " + a.reason;
                break;
            }
        }
    } else {
        failed_ai = cs.message();
    }

    if (!canary_ok) {
        b.refused_versions.insert(target_version);
        b.target_version.clear();
        const auto mit = metas_.find(harness);
        if (mit != metas_.end() && !mit->second.can_check) {
            b.held_version = b.installed_version;
        }
        Status rs = ports.restore_backup(b.program, kept_backup);
        b.phase = UpdatePhase::Idle;
        res.end = UpdateResult::End::RolledBack;
        res.why = "canary failed (" + failed_ai + "); rolled back to " + b.installed_version;
        res.rollback_failed = !rs.is_ok();
        return res;
    }

    b.installed_version = target_version;
    b.target_version.clear();
    b.held_version.clear();
    b.last_check_ms = now_ms;
    b.never_checked = false;
    b.phase = UpdatePhase::Idle;
    res.end = UpdateResult::End::Updated;
    return res;
}

const UpdateBook* HarnessUpdaterEngine::book(const std::string& harness) const {
    auto it = books_.find(harness);
    return it == books_.end() ? nullptr : &it->second;
}

Status HarnessUpdaterEngine::save_to_store(store::Store& st) const {
    return st.transact([&](store::Transaction& tx) {
        for (const auto& [h, b] : books_) {
            JsonValue::Object o;
            o["harness"] = b.harness;
            o["program"] = b.program;
            o["installed_version"] = b.installed_version;
            o["latest_version"] = b.latest_version;
            o["target_version"] = b.target_version;
            o["last_check_ms"] = JsonValue(b.last_check_ms);
            o["never_checked"] = b.never_checked;
            o["held_version"] = b.held_version;
            o["too_old"] = b.too_old;
            o["too_old_seen_version"] = b.too_old_seen_version;
            JsonValue::Array ref;
            for (const auto& rv : b.refused_versions) ref.emplace_back(rv);
            o["refused_versions"] = JsonValue(std::move(ref));
            const std::string dump = JsonValue(std::move(o)).dump();
            Bytes raw(reinterpret_cast<const std::uint8_t*>(dump.data()),
                      reinterpret_cast<const std::uint8_t*>(dump.data()) + dump.size());
            Status ps = tx.put(std::string(kKind), h, raw, store::SchemaVersion{1, 0, 1});
            if (!ps.is_ok()) return ps;
        }
        return Status::ok();
    });
}

Status HarnessUpdaterEngine::load_from_store(const store::Store& st) {
    for (const auto& r : st.list(std::string(kKind))) {
        const std::string txt(reinterpret_cast<const char*>(r.value.data()), r.value.size());
        JsonValue doc;
        Status ps = parse_json(txt, doc);
        if (!ps.is_ok()) return ps;
        if (!doc.as_object()) return Status::refused("corrupt harness update record");
        UpdateBook b;
        b.harness = doc.get_str("harness").value_or(r.key);
        if (b.harness.empty()) return Status::refused("corrupt harness update record: empty harness");
        b.program = doc.get_str("program").value_or("");
        b.installed_version = doc.get_str("installed_version").value_or("");
        b.latest_version = doc.get_str("latest_version").value_or("");
        b.target_version = doc.get_str("target_version").value_or("");
        b.last_check_ms = doc.get_u64("last_check_ms").value_or(0);
        b.never_checked = doc.get_bool("never_checked").value_or(true);
        b.held_version = doc.get_str("held_version").value_or("");
        b.too_old = doc.get_bool("too_old").value_or(false);
        b.too_old_seen_version = doc.get_str("too_old_seen_version").value_or("");
        if (const JsonValue* ref = doc.get("refused_versions"); ref && ref->as_array()) {
            for (const auto& item : *ref->as_array()) {
                if (const auto* s = item.as_string()) b.refused_versions.insert(*s);
            }
        }
        books_[b.harness] = std::move(b);
    }
    return Status::ok();
}

} // namespace nexus::app::drivers
