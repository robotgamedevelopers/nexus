// Pure policy engine for Engine Layer A4: slug/UID/group validation, roster partitioning,
// OS user creation plans (macOS dscl/sysadminctl, Linux groupadd/useradd), sudoers generation,
// and pre-flight validation of launch_as before privilege drop and Engine A5 Wall entry.
#include "internal.h"

#include <algorithm>
#include <cctype>
#include <set>

namespace nexus::app::users {
namespace detail {

std::string_view trim_slashes_sv(std::string_view p) noexcept {
    while (p.size() > 1 && p.back() == '/') p.remove_suffix(1);
    return p;
}

std::string trim_slashes(std::string p) {
    while (p.size() > 1 && p.back() == '/') p.pop_back();
    return p;
}

bool under_dir_sv(std::string_view path, std::string_view dir) noexcept {
    if (path.find('\0') != std::string_view::npos || dir.find('\0') != std::string_view::npos) return false;
    const std::string_view p = trim_slashes_sv(path);
    const std::string_view d = trim_slashes_sv(dir);
    if (p.empty() || d.empty()) return false;
    if (d == "/") return p[0] == '/';
    return p == d || (p.size() > d.size() && p.compare(0, d.size(), d) == 0 && p[d.size()] == '/');
}

bool under_dir(const std::string& path, const std::string& dir) {
    return under_dir_sv(path, dir);
}

std::string owner_ace(const std::string& owner_user) {
    return "user:" + owner_user +
           " allow list,add_file,search,delete,add_subdirectory,delete_child,readattr,writeattr,"
           "readextattr,writeextattr,readsecurity,writesecurity,chown,read,write,append,execute,"
           "file_inherit,directory_inherit";
}

bool has_bad_path_bytes(std::string_view s) noexcept {
    for (char ch : s) {
        const auto c = static_cast<unsigned char>(ch);
        if (c < 0x20 || c == 0x7f) return true;
    }
    return false;
}

bool has_dotdot_segment(std::string_view path) noexcept {
    if (path == "..") return true;
    if (path.find("/../") != std::string_view::npos) return true;
    if (path.size() >= 3 && path.compare(0, 3, "../") == 0) return true;
    if (path.size() >= 3 && path.compare(path.size() - 3, 3, "/..") == 0) return true;
    return false;
}

bool is_forbidden_home_root(const std::string& raw, const std::string& owner_home) {
    if (has_bad_path_bytes(raw) || has_bad_path_bytes(owner_home)) return true;
    const std::string_view d = trim_slashes_sv(raw);
    if (d.empty() || d[0] != '/' || has_dotdot_segment(d)) return true;
    static const char* const kRoots[] = {
        "/", "/Users", "/Users/Shared", "/Volumes", "/Library", "/System", "/home",
        "/var", "/var/lib", "/tmp", "/private", "/private/tmp", "/private/var",
        "/etc", "/usr", "/bin", "/sbin",
    };
    for (const char* r : kRoots) {
        if (d == r) return true;
    }
    if (!owner_home.empty() && under_dir_sv(d, owner_home)) return true;
    return false;
}

}  // namespace detail

namespace {

bool slug_syntax_ok(const std::string& s) {
    if (s.empty() || s.size() > 31) return false;
    if (!(s[0] >= 'a' && s[0] <= 'z')) return false;
    for (char c : s) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

bool is_system_reserved_name(const std::string& s) {
    static const char* const kReserved[] = {
        "root", "daemon", "bin", "sys", "sync", "games", "man", "lp", "mail", "news",
        "uucp", "proxy", "www-data", "backup", "list", "irc", "gnats", "nobody", "nogroup",
        "sshd", "wheel", "sudo", "admin", "adm", "staff", "operator", "docker", "nexus",
        // The fleet's own service login: no AI is ever made it (only the admin AI reaches root, glenn or nova).
        "nova",
    };
    for (const char* r : kReserved) {
        if (s == r) return true;
    }
    return false;
}

const std::vector<std::string>& launch_env_allowlist() {
    static const std::vector<std::string> kNames{
        "NEXUS_WALL_READ", "NEXUS_WALL_WRITE", "NEXUS_WALL_DENY",
        "NEXUS_TOOL_ANSWER", "LANG", "LC_ALL", "LC_CTYPE", "TERM", "TZ",
    };
    return kNames;
}

void push_unique_str(std::vector<std::string>& out, const std::string& v) {
    if (std::find(out.begin(), out.end(), v) == out.end()) out.push_back(v);
}

void check_dir_private_0700(const std::string& label, const std::string& path, std::uint32_t expected_uid,
                            const FsOps& fs, std::vector<Refusal>& refusals) {
    const FsStat st = fs.lstat_path(path);
    if (!st.exists) {
        refusals.push_back({"missing_" + label, label + " directory does not exist: " + path});
        return;
    }
    if (st.is_symlink) {
        refusals.push_back({"symlink_" + label, label + " must not be a symlink (O_NOFOLLOW): " + path});
        return;
    }
    if (!st.is_dir) {
        refusals.push_back({"not_dir_" + label, label + " is not a directory: " + path});
        return;
    }
    if (st.uid != expected_uid) {
        refusals.push_back({"wrong_owner_" + label,
                            label + " owner UID " + std::to_string(st.uid) + " != expected " +
                                std::to_string(expected_uid) + ": " + path});
    }
    if ((st.mode & 077u) != 0) {
        refusals.push_back({"wide_mode_" + label,
                            label + " permissions exceed 0700 (group/other bits set): " + path});
    }
}

bool paths_overlap(const std::string& a, const std::string& b) {
    if (a.empty() || b.empty()) return false;
    return detail::under_dir(a, b) || detail::under_dir(b, a);
}

}  // namespace

bool ascii_iequals(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

bool is_valid_ai_name(const std::string& name) {
    if (name.empty() || name.size() > 64) return false;
    const auto first = static_cast<unsigned char>(name[0]);
    if (!((first >= 'a' && first <= 'z') || (first >= 'A' && first <= 'Z'))) return false;
    for (char ch : name) {
        const auto c = static_cast<unsigned char>(ch);
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
                        c == '-';
        if (!ok) return false;
    }
    return true;
}

bool is_privileged_group(const std::string& group) {
    const std::string_view g(group);
    static constexpr std::string_view kPriv[] = {
        "root", "wheel", "sudo", "admin", "adm", "docker", "staff",
        "operator", "shadow", "disk", "kmem", "sys", "lpadmin", "netdev",
    };
    for (std::string_view p : kPriv) {
        if (ascii_iequals(g, p)) return true;
    }
    return false;
}

bool is_valid_owner_login(const std::string& name, std::string* out_why) {
    if (!slug_syntax_ok(name)) {
        if (out_why) *out_why = "owner login must match ^[a-z][a-z0-9_-]{0,30}$";
        return false;
    }
    if (is_system_reserved_name(name)) {
        if (out_why) *out_why = "owner login cannot be reserved system name '" + name + "'";
        return false;
    }
    return true;
}

bool is_valid_unix_slug(const std::string& slug, const std::vector<std::string>& extra_reserved,
                        std::string* out_why) {
    if (!slug_syntax_ok(slug)) {
        if (out_why) *out_why = "unix slug must match ^[a-z][a-z0-9_-]{0,30}$ (no flags, dots, uppercase, or leading digit/_)";
        return false;
    }
    if (is_system_reserved_name(slug) || slug == "glenn" || slug == "patrick") {
        if (out_why) *out_why = "unix slug '" + slug + "' is a reserved or protected owner name";
        return false;
    }
    for (const std::string& r : extra_reserved) {
        if (!r.empty() && slug == r) {
            if (out_why) *out_why = "unix slug '" + slug + "' collides with machine owner name";
            return false;
        }
    }
    return true;
}

bool is_safe_unpriv_uid(std::uint32_t uid, std::uint32_t owner_uid) {
    return uid != 0 && uid >= kMinUnprivUid && uid != owner_uid;
}

std::uint32_t canonical_ai_uid(const std::string& slug) {
    if (slug == "stella") return 451;
    if (slug == "johnny") return 452;
    if (slug == "emma") return 453;
    if (slug == "alex") return 454;
    if (slug == "aurora") return 455;
    return 0;
}

RosterPlan plan_roster(const std::vector<SeatSpec>& specs, const std::vector<std::uint32_t>& existing_uids) {
    RosterPlan out;
    if (specs.empty()) {
        out.refusals.push_back({"empty_roster", "at least one AI seat must be configured"});
        return out;
    }

    std::vector<std::string> all_owners;
    std::set<std::uint32_t> owner_uids;
    std::set<std::uint32_t> taken_uids(existing_uids.begin(), existing_uids.end());
    for (const SeatSpec& s : specs) {
        if (!s.owner_user.empty()) push_unique_str(all_owners, s.owner_user);
        if (s.owner_uid != 0) {
            owner_uids.insert(s.owner_uid);
            taken_uids.insert(s.owner_uid);
        }
    }

    // One principal namespace (audit r1, identity): every AI name, every unix slug and every owner login names exactly
    // one party. SeatCapabilityGate resolves a principal by AI name or by slug, and the engine compares a caller with
    // the owner login, so a name that is also another seat's slug or an owner's login (in any letter case) would let
    // one party be read as another. A seat may share one name with itself only: its ai_name equal to its own slug, or
    // the admin seat's slug, which is its owner's login.
    struct NameClaim {
        std::string name;
        std::size_t seat;
    };
    std::vector<NameClaim> claims;
    for (std::size_t i = 0; i < specs.size(); ++i) {
        const SeatSpec& s = specs[i];
        if (!s.ai_name.empty() && !is_valid_ai_name(s.ai_name)) {
            out.refusals.push_back({"invalid_ai_name",
                                    "seat " + std::to_string(i) +
                                        ": AI name must match ^[A-Za-z][A-Za-z0-9_-]{0,63}$ (plain ASCII, no look-alikes)"});
        }
        if (!s.ai_name.empty()) claims.push_back({s.ai_name, i});
        if (i != 0 && !s.unix_slug.empty() && s.unix_slug != s.ai_name) claims.push_back({s.unix_slug, i});
    }
    for (std::size_t a = 0; a < claims.size(); ++a) {
        for (const std::string& owner : all_owners) {
            if (ascii_iequals(claims[a].name, owner)) {
                out.refusals.push_back({"name_collides_owner",
                                        "seat name '" + claims[a].name + "' is also the owner login '" + owner +
                                            "'; an AI and a person must never share a name"});
            }
        }
        for (std::size_t b = a + 1; b < claims.size(); ++b) {
            if (claims[a].seat != claims[b].seat && ascii_iequals(claims[a].name, claims[b].name)) {
                out.refusals.push_back({"name_collides_seat",
                                        "name '" + claims[b].name + "' is claimed by two seats (" +
                                            specs[claims[a].seat].ai_name + ", " + specs[claims[b].seat].ai_name +
                                            "); AI names and unix slugs share one namespace, ignoring case"});
            }
        }
    }
    if (!out.refusals.empty()) return out;

    std::set<std::string> seen_ai;
    std::set<std::string> seen_slugs;
    struct OwnedDirs {
        std::string owner;
        std::string ai;
        std::string home;
        std::string tmp;
    };
    std::vector<OwnedDirs> seen_dirs;

    for (std::size_t i = 0; i < specs.size(); ++i) {
        const SeatSpec& s = specs[i];
        if (s.ai_name.empty()) {
            out.refusals.push_back({"empty_ai_name", "seat " + std::to_string(i) + " missing ai_name"});
            continue;
        }
        if (!seen_ai.insert(s.ai_name).second) {
            out.refusals.push_back({"duplicate_ai", "duplicate AI seat name '" + s.ai_name + "'"});
            continue;
        }
        std::string why;
        if (!is_valid_owner_login(s.owner_user, &why)) {
            out.refusals.push_back({"invalid_owner", s.ai_name + ": " + why});
            continue;
        }
        if (s.owner_uid == 0) {
            out.refusals.push_back({"root_owner_uid", s.ai_name + ": owner_uid cannot be 0"});
            continue;
        }

        if (i == 0) {
            // First configured AI is unconditionally the admin seat running as host owner.
            if (!s.unix_slug.empty() && s.unix_slug != s.owner_user) {
                out.refusals.push_back({"admin_unix_slug",
                                        s.ai_name + " is the first/admin AI seat and must run as owner '" + s.owner_user +
                                            "', not dedicated unix_slug '" + s.unix_slug + "'"});
                continue;
            }
            for (const std::string& g : s.extra_groups) {
                if (is_privileged_group(g)) {
                    out.refusals.push_back({"privileged_group", s.ai_name + ": privileged group forbidden: " + g});
                }
            }
            if (out.refusals.empty()) {
                out.seats.push_back(SeatAssignment{
                    s.ai_name, wall::SeatRole::admin, s.owner_user, s.owner_user, s.owner_uid,
                    s.owner_uid, s.owner_uid, s.home_dir, s.tmp_dir,
                    "admin_seat_runs_as_owner:" + s.owner_user + ":uid=" + std::to_string(s.owner_uid)});
            }
            seen_dirs.push_back({s.owner_user, s.ai_name, s.home_dir, s.tmp_dir});
            continue;
        }

        if (s.explicit_admin) {
            out.refusals.push_back({"multiple_admin_seats",
                                    s.ai_name + " cannot claim admin seat; only the first AI is admin"});
            continue;
        }
        if (!is_valid_unix_slug(s.unix_slug, all_owners, &why)) {
            out.refusals.push_back({"invalid_slug", s.ai_name + ": " + why});
            continue;
        }
        if (!seen_slugs.insert(s.unix_slug).second) {
            out.refusals.push_back({"duplicate_slug",
                                    "unix_slug '" + s.unix_slug + "' already assigned to another AI"});
            continue;
        }
        for (const std::string& g : s.extra_groups) {
            if (is_privileged_group(g)) {
                out.refusals.push_back({"privileged_group",
                                        s.ai_name + ": cannot place AI user in privileged group '" + g + "'"});
            }
        }
        if (detail::is_forbidden_home_root(s.home_dir, s.owner_home)) {
            out.refusals.push_back({"unsafe_home_dir",
                                    s.ai_name + ": home_dir unsafe or under owner home: " + s.home_dir});
        }
        if (detail::is_forbidden_home_root(s.tmp_dir, s.owner_home)) {
            out.refusals.push_back({"unsafe_tmp_dir",
                                    s.ai_name + ": tmp_dir unsafe or under owner home: " + s.tmp_dir});
        }
        if (paths_overlap(s.home_dir, s.tmp_dir)) {
            out.refusals.push_back({"overlapping_home_tmp",
                                    s.ai_name + ": home_dir and tmp_dir must be separate directories"});
        }
        for (const OwnedDirs& prev : seen_dirs) {
            if (paths_overlap(s.home_dir, prev.home) || paths_overlap(s.home_dir, prev.tmp) ||
                paths_overlap(s.tmp_dir, prev.home) || paths_overlap(s.tmp_dir, prev.tmp)) {
                out.refusals.push_back({"shared_ai_dir",
                                        s.ai_name + " (" + s.owner_user + ") path overlaps " + prev.ai +
                                            " (" + prev.owner + ")"});
            }
        }

        std::uint32_t uid = 0;
        if (s.requested_uid != 0) {
            if (!is_safe_unpriv_uid(s.requested_uid, s.owner_uid) ||
                owner_uids.count(s.requested_uid) != 0 ||
                s.requested_uid < kHiddenUidMin ||
                (s.os == wall::TargetOS::macos && s.requested_uid > kHiddenUidMax) ||
                taken_uids.count(s.requested_uid) != 0) {
                out.refusals.push_back({"invalid_uid",
                                        s.ai_name + ": requested UID " + std::to_string(s.requested_uid) +
                                            " rejected (must be unprivileged, unique, >= 451" +
                                            (s.os == wall::TargetOS::macos ? " and <= 499" : "") + ")"});
                continue;
            }
            uid = s.requested_uid;
        } else {
            const std::uint32_t canon = canonical_ai_uid(s.unix_slug);
            if (canon != 0 && taken_uids.count(canon) == 0) {
                uid = canon;
            } else {
                for (std::uint32_t cand = kHiddenUidMin; cand <= kHiddenUidMax; ++cand) {
                    if (taken_uids.count(cand) == 0) {
                        uid = cand;
                        break;
                    }
                }
            }
            if (uid == 0) {
                out.refusals.push_back({"uid_exhausted", s.ai_name + ": no free hidden UID in 451..499"});
                continue;
            }
        }
        taken_uids.insert(uid);
        seen_dirs.push_back({s.owner_user, s.ai_name, s.home_dir, s.tmp_dir});
        out.seats.push_back(SeatAssignment{
            s.ai_name, wall::SeatRole::ai, s.unix_slug, s.owner_user, s.owner_uid,
            uid, uid, s.home_dir, s.tmp_dir,
            "isolated_ai_user:" + s.unix_slug + ":owner=" + s.owner_user + ":uid=" + std::to_string(uid)});
    }
    return out;
}

ParsedHelperCall parse_helper_argv(const std::vector<std::string>& argv) {
    ParsedHelperCall res;
    if (argv.empty()) {
        res.why = "empty helper argv";
        return res;
    }
    for (const std::string& arg : argv) {
        if (detail::has_bad_path_bytes(arg)) {
            res.why = "helper argv contains NUL or control characters";
            return res;
        }
    }
    const std::string& bin = argv[0];
    if (bin.empty() || bin[0] != '/' || detail::has_dotdot_segment(bin)) {
        res.why = "helper binary path must be normalized absolute path";
        return res;
    }
    std::size_t idx = 1;
    if (argv.size() == 4 && argv[1] == "server") idx = 2;
    else if (argv.size() != 3) {
        res.why = "unexpected helper argument count (expected fixed verb + slug shape)";
        return res;
    }
    const std::string& verb = argv[idx];
    const std::string& slug = argv[idx + 1];
    std::string slug_why;
    if (!is_valid_unix_slug(slug, {}, &slug_why)) {
        res.why = slug_why;
        return res;
    }
    if (verb == kEnsureVerb) {
        res.verb = HelperVerb::user_add;
    } else if (verb == kLaunchVerb || verb == kRunAsVerb) {
        res.verb = HelperVerb::ai_launch;
    } else {
        res.why = "unknown privileged helper verb '" + verb + "'";
        return res;
    }
    res.slug = slug;
    res.ok = true;
    return res;
}

std::string runtime_root(const std::string& owner_user, bool macos) {
    if (!is_valid_owner_login(owner_user)) return {};
    return (macos ? "/Users/Shared/nexus-" : "/var/lib/nexus-") + owner_user;
}

std::vector<std::string> sudo_launch_argv(const std::string& runtime, const std::string& slug) {
    return {"/usr/bin/sudo", "-n", "-C", "5", "-u", slug, "--",
            detail::trim_slashes(runtime) + "/bin/nexus", "server", kLaunchVerb, slug};
}

std::string sudoers_text(const std::string& owner_user, const std::string& runtime,
                         const std::vector<std::string>& users) {
    if (!is_valid_owner_login(owner_user) || runtime.empty() || runtime[0] != '/' ||
        detail::has_bad_path_bytes(runtime) || detail::has_dotdot_segment(runtime) || users.empty()) {
        return {};
    }
    for (const std::string& u : users) {
        if (!is_valid_unix_slug(u, {owner_user})) return {};
    }
    const std::string program = detail::trim_slashes(runtime) + "/bin/nexus";
    std::string out =
        "# nexus: the nexus server, running as " + owner_user + ", starts each AI's harness as its own Unix user.\n"
        "# One command per user, fixed argv: env_reset, closefrom_override (fds 3 & 4), no PTY.\n"
        "Cmnd_Alias NEXUS_AI_LAUNCH = ";
    for (std::size_t i = 0; i < users.size(); ++i) {
        out += (i == 0 ? "" : ", \\\n    ") + program + " server " + kLaunchVerb + " " + users[i];
    }
    out += "\nDefaults!NEXUS_AI_LAUNCH env_reset, closefrom_override, !use_pty, !log_output, !lecture\n";
    for (const std::string& u : users) {
        out += owner_user + " ALL = (" + u + ") NOPASSWD: " + program + " server " + kLaunchVerb + " " + u + "\n";
    }
    return out;
}

std::vector<std::string> allowed_launch_env(const std::vector<std::string>& env, std::vector<std::string>* dropped) {
    std::vector<std::string> out;
    const auto& allow = launch_env_allowlist();
    for (const std::string& entry : env) {
        const std::size_t eq = entry.find('=');
        if (eq == std::string::npos || eq == 0) continue;
        const std::string key = entry.substr(0, eq);
        if (std::find(allow.begin(), allow.end(), key) != allow.end()) {
            out.push_back(entry);
        } else if (dropped != nullptr) {
            dropped->push_back(key);
        }
    }
    return out;
}

EnsureUserPlan plan_ensure_user(const EnsureUserSpec& spec, const OsAccountBackend& os, const FsOps& fs) {
    EnsureUserPlan plan;
    plan.slug = spec.slug;
    if (spec.role == wall::SeatRole::admin) {
        plan.refusals.push_back({"admin_no_create",
                                 "admin seat runs as host owner login and must never create an AI user"});
        return plan;
    }
    if (spec.role == wall::SeatRole::child) {
        plan.refusals.push_back({"child_uses_parent_user",
                                 "child subagents inherit their parent AI's Unix user and enter A5 wall"});
        return plan;
    }

    std::vector<std::string> reserved = spec.owner_names;
    if (!spec.owner_user.empty()) push_unique_str(reserved, spec.owner_user);
    std::string why;
    if (!is_valid_owner_login(spec.owner_user, &why)) {
        plan.refusals.push_back({"invalid_owner", why});
    }
    if (!is_valid_unix_slug(spec.slug, reserved, &why)) {
        plan.refusals.push_back({"invalid_slug", why});
    }
    const std::uint32_t uid = spec.uid;
    const std::uint32_t gid = spec.gid != 0 ? spec.gid : uid;
    if (!is_safe_unpriv_uid(uid, spec.owner_uid) || uid == 0 ||
        (spec.os == wall::TargetOS::macos && (uid < kHiddenUidMin || uid > kHiddenUidMax)) ||
        (spec.os == wall::TargetOS::linux_os && uid < kMinUnprivUid)) {
        plan.refusals.push_back({"unsafe_uid",
                                 "AI UID " + std::to_string(uid) + " rejected (must be >= " +
                                     std::to_string(spec.os == wall::TargetOS::macos ? kHiddenUidMin : kMinUnprivUid) +
                                     ", != 0, != owner_uid)"});
    }
    if (gid < kMinUnprivUid || gid != uid) {
        plan.refusals.push_back({"unsafe_gid",
                                 "AI primary GID " + std::to_string(gid) + " must equal private UID " +
                                     std::to_string(uid)});
    }
    plan.uid = uid;
    plan.gid = gid;
    plan.groups = {kSharedGroup};
    for (const std::string& g : spec.extra_groups) {
        if (is_privileged_group(g)) {
            plan.refusals.push_back({"sudoer_group", "refusing privileged group membership: " + g});
        } else if (!g.empty()) {
            push_unique_str(plan.groups, g);
        }
    }
    if (detail::is_forbidden_home_root(spec.home_dir, spec.owner_home)) {
        plan.refusals.push_back({"unsafe_home_dir", "home_dir unsafe or inside owner home: " + spec.home_dir});
    }
    if (detail::is_forbidden_home_root(spec.tmp_dir, spec.owner_home)) {
        plan.refusals.push_back({"unsafe_tmp_dir", "tmp_dir unsafe or inside owner home: " + spec.tmp_dir});
    }
    if (paths_overlap(spec.home_dir, spec.tmp_dir)) {
        plan.refusals.push_back({"overlapping_home_tmp", "home_dir and tmp_dir must be separate"});
    }

    for (const auto& [label, path] : {std::make_pair(std::string("home"), spec.home_dir),
                                      std::make_pair(std::string("tmp"), spec.tmp_dir)}) {
        if (path.empty()) continue;
        const FsStat st = fs.lstat_path(path);
        if (st.exists && st.is_symlink) {
            plan.refusals.push_back({"symlink_" + label, label + " path must not be a symlink: " + path});
        } else if (st.exists && !st.is_dir) {
            plan.refusals.push_back({"not_dir_" + label, label + " path exists and is not a directory: " + path});
        } else if (st.exists && st.uid != uid && st.uid != spec.owner_uid) {
            plan.refusals.push_back({"foreign_owner_" + label,
                                     label + " owned by unexpected UID " + std::to_string(st.uid)});
        }
    }

    const UserRecord existing = os.lookup_user(spec.slug);
    if (existing.exists) {
        plan.already_exists = true;
        if (!is_safe_unpriv_uid(existing.uid, spec.owner_uid) || existing.uid != uid) {
            plan.refusals.push_back({"existing_user_uid_mismatch",
                                     "existing user " + spec.slug + " has unsafe or mismatched UID " +
                                         std::to_string(existing.uid)});
        }
        if (existing.gid != gid) {
            plan.refusals.push_back({"existing_user_gid_mismatch",
                                     "existing user " + spec.slug + " has mismatched GID " +
                                         std::to_string(existing.gid)});
        }
        bool has_shared = false;
        for (const std::string& g : existing.groups) {
            if (g == kSharedGroup) has_shared = true;
            if (is_privileged_group(g)) {
                plan.refusals.push_back({"existing_user_privileged_group",
                                         "existing user " + spec.slug + " belongs to privileged group '" + g + "'"});
            }
        }
        if (!has_shared) {
            plan.refusals.push_back({"missing_shared_group",
                                     "existing user " + spec.slug + " is not in group " + kSharedGroup});
        }
    } else if (os.uid_in_use(uid)) {
        plan.refusals.push_back({"uid_in_use", "target UID " + std::to_string(uid) + " is already in use"});
    }

    if (!plan.ok()) return plan;

    const std::string uid_str = std::to_string(uid);
    const std::string gid_str = std::to_string(gid);
    const std::string shared_gid_str = std::to_string(kSharedGroupGid);
    if (!plan.already_exists) {
        if (spec.os == wall::TargetOS::macos) {
            const GroupRecord grp = os.lookup_group(kSharedGroup);
            if (!grp.exists) {
                plan.os_commands.push_back({"/usr/bin/dscl", ".", "-create", "/Groups/" + std::string(kSharedGroup)});
                plan.os_commands.push_back({"/usr/bin/dscl", ".", "-create", "/Groups/" + std::string(kSharedGroup),
                                            "PrimaryGroupID", shared_gid_str});
            }
            if (std::find(grp.members.begin(), grp.members.end(), spec.owner_user) == grp.members.end()) {
                plan.os_commands.push_back({"/usr/bin/dscl", ".", "-append", "/Groups/" + std::string(kSharedGroup),
                                            "GroupMembership", spec.owner_user});
            }
            if (spec.use_sysadminctl) {
                plan.os_commands.push_back({"/usr/sbin/sysadminctl", "-addUser", spec.slug, "-UID", uid_str,
                                            "-GID", gid_str, "-shell", "/usr/bin/false", "-home", spec.home_dir});
            } else {
                plan.os_commands.push_back({"/usr/bin/dscl", ".", "-create", "/Groups/" + spec.slug});
                plan.os_commands.push_back({"/usr/bin/dscl", ".", "-create", "/Groups/" + spec.slug,
                                            "PrimaryGroupID", gid_str});
                plan.os_commands.push_back({"/usr/bin/dscl", ".", "-create", "/Users/" + spec.slug});
                plan.os_commands.push_back({"/usr/bin/dscl", ".", "-create", "/Users/" + spec.slug, "UniqueID", uid_str});
                plan.os_commands.push_back({"/usr/bin/dscl", ".", "-create", "/Users/" + spec.slug, "PrimaryGroupID", gid_str});
                plan.os_commands.push_back({"/usr/bin/dscl", ".", "-create", "/Users/" + spec.slug, "UserShell", "/usr/bin/false"});
                plan.os_commands.push_back({"/usr/bin/dscl", ".", "-create", "/Users/" + spec.slug, "NFSHomeDirectory", spec.home_dir});
                plan.os_commands.push_back({"/usr/bin/dscl", ".", "-create", "/Users/" + spec.slug, "RealName", "Nexus AI " + spec.slug});
            }
            plan.os_commands.push_back({"/usr/bin/dscl", ".", "-create", "/Users/" + spec.slug, "Password", "*"});
            plan.os_commands.push_back({"/usr/bin/dscl", ".", "-create", "/Users/" + spec.slug, "IsHidden", "1"});
            plan.os_commands.push_back({"/usr/bin/dscl", ".", "-append", "/Groups/" + std::string(kSharedGroup),
                                        "GroupMembership", spec.slug});
        } else {
            const GroupRecord grp = os.lookup_group(kSharedGroup);
            if (!grp.exists) {
                plan.os_commands.push_back({"/usr/sbin/groupadd", "-f", "-g", shared_gid_str, kSharedGroup});
            }
            if (std::find(grp.members.begin(), grp.members.end(), spec.owner_user) == grp.members.end()) {
                plan.os_commands.push_back({"/usr/sbin/usermod", "-a", "-G", kSharedGroup, spec.owner_user});
            }
            plan.os_commands.push_back({"/usr/sbin/groupadd", "-f", "-g", gid_str, spec.slug});
            plan.os_commands.push_back({"/usr/sbin/useradd", "--system", "--no-create-home", "-u", uid_str,
                                        "-g", gid_str, "-G", kSharedGroup, "-d", spec.home_dir,
                                        "-s", "/usr/sbin/nologin", "-c", "Nexus AI " + spec.slug, spec.slug});
            plan.os_commands.push_back({"/usr/bin/passwd", "-l", spec.slug});
        }
    }

    // Owner ACL FIRST before non-following chown (-h, NEVER -R!) + strict 0700; recursive subtree tightening
    // runs via descriptor-anchored FsOps::secure_tree_0700 (openat O_NOFOLLOW | O_DIRECTORY + fchownat).
    for (const std::string& dir : {spec.home_dir, spec.tmp_dir}) {
        if (spec.os == wall::TargetOS::macos) {
            plan.acl_commands.push_back({"/bin/chmod", "+a", detail::owner_ace(spec.owner_user), dir});
        } else {
            plan.acl_commands.push_back({"/usr/bin/setfacl", "-m",
                                         "u:" + spec.owner_user + ":rwX,d:u:" + spec.owner_user + ":rwX", dir});
        }
        plan.acl_commands.push_back({"/usr/sbin/chown", "-h", spec.slug + ":" + spec.slug, dir});
        plan.acl_commands.push_back({"/bin/chmod", "0700", dir});
    }
    return plan;
}

LaunchAsPlan plan_launch_as(const LaunchAsSpec& spec, const wall::HostCapabilities& host, const OsAccountBackend& os,
                            const FsOps& fs, const wall::SecretDetector& detector) {
    LaunchAsPlan plan;
    plan.role = spec.role;

    std::vector<wall::SecretFinding> secret_findings;
    if (!wall::EnvArgvGuard::check(spec.argv, spec.env, detector, secret_findings)) {
        for (const auto& f : secret_findings) {
            plan.refusals.push_back({"secret_in_env_or_argv", f.location + ": " + f.reason});
        }
    }

    std::string why;
    if (!is_valid_owner_login(spec.owner_user, &why)) {
        plan.refusals.push_back({"invalid_owner", why});
    }
    if (spec.owner_uid == 0) {
        plan.refusals.push_back({"root_owner_uid", "owner_uid must be non-root"});
    }

    if (spec.role == wall::SeatRole::admin) {
        if (!spec.launch_as_owner) {
            plan.refusals.push_back({"admin_requires_owner_flag",
                                     "admin seat runs as host owner login and must set launch_as_owner=true"});
            return plan;
        }
        plan.runs_as_owner = true;
        plan.target_uid = spec.owner_uid;
        plan.target_gid = spec.owner_uid;
        plan.audit_events.push_back("admin_seat_as_owner:" + spec.ai_name + ":" + spec.owner_user);
        if (spec.admin_unwalled) plan.audit_events.push_back("admin_unwalled_explicit:" + spec.ai_name);
    } else {
        if (spec.launch_as_owner) {
            plan.refusals.push_back({"non_admin_as_owner",
                                     "non-admin AI '" + spec.ai_name + "' cannot run as host owner '" + spec.owner_user + "'"});
            return plan;
        }
        if (spec.admin_unwalled) {
            plan.refusals.push_back({"non_admin_unwalled",
                                     "non-admin AI '" + spec.ai_name + "' cannot opt out of A5 wall"});
            return plan;
        }
        std::vector<std::string> reserved = spec.owner_names;
        if (!spec.owner_user.empty()) push_unique_str(reserved, spec.owner_user);
        if (!is_valid_unix_slug(spec.slug, reserved, &why)) {
            plan.refusals.push_back({"invalid_slug", why});
            return plan;
        }
        const UserRecord u = os.lookup_user(spec.slug);
        if (!u.exists) {
            plan.refusals.push_back({"missing_ai_user", "AI Unix user '" + spec.slug + "' does not exist (run user-add)"});
            return plan;
        }
        if (!is_safe_unpriv_uid(u.uid, spec.owner_uid) || u.gid < kMinUnprivUid) {
            plan.refusals.push_back({"unsafe_uid",
                                     "AI Unix user '" + spec.slug + "' has unsafe UID/GID (" +
                                         std::to_string(u.uid) + "/" + std::to_string(u.gid) + ")"});
        }
        bool in_shared = false;
        for (const std::string& g : u.groups) {
            if (g == kSharedGroup) in_shared = true;
            if (is_privileged_group(g)) {
                plan.refusals.push_back({"sudoer_group",
                                         "AI Unix user '" + spec.slug + "' in privileged group '" + g + "'"});
            }
        }
        if (!in_shared) {
            plan.refusals.push_back({"missing_shared_group",
                                     "AI Unix user '" + spec.slug + "' is not a member of " + kSharedGroup});
        }
        const GroupRecord shared_grp = os.lookup_group(kSharedGroup);
        std::uint32_t shared_gid = shared_grp.exists ? shared_grp.gid : kSharedGroupGid;
        if (shared_gid == 0) {
            plan.refusals.push_back({"unsafe_shared_gid", "shared group nexus-ai cannot have GID 0"});
        }

        check_dir_private_0700("home", spec.home_dir, u.uid, fs, plan.refusals);
        check_dir_private_0700("tmp", spec.tmp_dir, u.uid, fs, plan.refusals);
        if (!fs.path_reachable_by(spec.home_dir, spec.slug, u.groups)) {
            plan.refusals.push_back({"unreachable_home",
                                     "user '" + spec.slug + "' cannot traverse ancestors of " + spec.home_dir});
        }

        plan.target_uid = u.uid;
        plan.target_gid = u.gid;
        plan.target_sup_gids = {u.gid};
        if (shared_gid != u.gid && shared_gid != 0) plan.target_sup_gids.push_back(shared_gid);
        plan.audit_events.push_back("launch_as_ai_user:" + spec.slug + ":uid=" + std::to_string(u.uid));
    }

    wall::WallPolicySpec& w = plan.wall_spec;
    w.role = spec.role;
    w.admin_unwalled = (spec.role == wall::SeatRole::admin) ? spec.admin_unwalled : false;
    w.seat_name = spec.role == wall::SeatRole::admin ? spec.owner_user : spec.slug;
    w.login_home = spec.owner_home;
    w.ai_home = spec.home_dir;
    w.tmp_dir = spec.tmp_dir;
    w.cwd = spec.home_dir;
    w.sibling_homes = spec.sibling_homes;
    w.extra_read_dirs = spec.extra_read_dirs;
    w.extra_write_dirs = spec.extra_write_dirs;
    w.net_deny = spec.net_deny;
    w.net_allow = spec.net_allow;
    w.no_ssh = (spec.role == wall::SeatRole::admin) ? spec.no_ssh : true;
    w.strip_agent_env = true;
    w.ssh_stand_in_dir = spec.ssh_stand_in_dir;
    w.push_guard_dir = spec.push_guard_dir;
    w.require_push_guard = spec.require_push_guard;
    w.argv = spec.argv;
    w.pass_env = launch_env_allowlist();
    w.caller_env = allowed_launch_env(spec.env);
    w.explicit_env = {
        "HOME=" + spec.home_dir,
        "USER=" + w.seat_name,
        "LOGNAME=" + w.seat_name,
        "TMPDIR=" + spec.tmp_dir,
    };

    plan.wall_plan = wall::build_plan(w, host, detector);
    for (const wall::Refusal& r : plan.wall_plan.refusals) {
        plan.refusals.push_back({"wall:" + r.code, r.detail});
    }
    return plan;
}


namespace {

bool is_admin_only_capability(std::string_view cap) noexcept {
    return cap == "admin" || cap == "users.launch_as_owner" || cap == "users.root" ||
           cap == "users.manage" || cap == "jobs.unwalled";
}

bool valid_cap_token(std::string_view s) noexcept {
    if (s.empty() || s.size() > 64) return false;
    for (char ch : s) {
        const auto c = static_cast<unsigned char>(ch);
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

}  // namespace

Status SeatCapabilityGate::configure(const RosterPlan& roster,
                                     const std::vector<CapabilityGrant>& grants,
                                     std::vector<Refusal>* out_refusals) {
    if (out_refusals) out_refusals->clear();
    if (!roster.ok()) {
        return {false, "invalid_roster", "cannot configure capability gate from refused roster"};
    }

    // A principal resolves by AI name or slug: refuse a roster in which one string (ignoring case) would name two
    // seats, whoever built the RosterPlan (audit r1, identity).
    for (std::size_t a = 0; a < roster.seats.size(); ++a) {
        const SeatAssignment& sa = roster.seats[a];
        for (std::size_t b = a + 1; b < roster.seats.size(); ++b) {
            const SeatAssignment& sb = roster.seats[b];
            const std::string_view an[] = {sa.ai_name, sa.unix_slug};
            const std::string_view bn[] = {sb.ai_name, sb.unix_slug};
            for (std::string_view x : an) {
                for (std::string_view y : bn) {
                    if (!x.empty() && ascii_iequals(x, y)) {
                        return {false, "ambiguous_principal",
                                "'" + std::string(y) + "' names both " + sa.ai_name + " and " + sb.ai_name};
                    }
                }
            }
        }
    }

    std::string arena;
    std::size_t est = 0;
    for (const SeatAssignment& s : roster.seats) est += s.ai_name.size() + s.unix_slug.size();
    for (const CapabilityGrant& g : grants) est += g.principal.size() + g.capability.size();
    arena.reserve(est + 64);

    auto intern = [&](std::string_view str) -> std::pair<std::size_t, std::size_t> {
        const std::size_t off = arena.size();
        arena.append(str.data(), str.size());
        return {off, str.size()};
    };

    std::vector<IndexedSeat> seats;
    seats.reserve(roster.seats.size());
    for (const SeatAssignment& s : roster.seats) {
        auto [no, nl] = intern(s.ai_name);
        auto [so, sl] = intern(s.unix_slug);
        seats.push_back(IndexedSeat{no, nl, so, sl, s.role, s.uid});
    }
    std::sort(seats.begin(), seats.end(), [&](const IndexedSeat& a, const IndexedSeat& b) {
        return std::string_view(arena.data() + a.name_off, a.name_len) <
               std::string_view(arena.data() + b.name_off, b.name_len);
    });

    auto find_seat = [&](std::string_view prin) -> const IndexedSeat* {
        auto it = std::lower_bound(seats.begin(), seats.end(), prin,
                                   [&](const IndexedSeat& s, std::string_view key) {
                                       return std::string_view(arena.data() + s.name_off, s.name_len) < key;
                                   });
        if (it != seats.end() && std::string_view(arena.data() + it->name_off, it->name_len) == prin) {
            return &(*it);
        }
        for (const IndexedSeat& s : seats) {
            if (s.slug_len > 0 && std::string_view(arena.data() + s.slug_off, s.slug_len) == prin) {
                return &s;
            }
        }
        return nullptr;
    };

    std::vector<IndexedGrant> indexed_grants;
    indexed_grants.reserve(grants.size());
    std::vector<Refusal> local_refs;

    for (const CapabilityGrant& g : grants) {
        if (detail::has_bad_path_bytes(g.principal) || !valid_cap_token(g.capability)) {
            local_refs.push_back({"invalid_capability_syntax",
                                  "invalid principal or capability syntax for '" + g.principal + "'"});
            continue;
        }
        const IndexedSeat* seat = find_seat(g.principal);
        if (seat == nullptr) {
            local_refs.push_back({"unknown_principal",
                                  "capability grant references unknown seat '" + g.principal + "'"});
            continue;
        }
        if (seat->role != wall::SeatRole::admin && is_admin_only_capability(g.capability)) {
            local_refs.push_back({"non_admin_escalation",
                                  "non-admin seat '" + g.principal + "' cannot hold '" + g.capability + "'"});
            continue;
        }
        // Normalize grant under canonical ai_name so lookups by either ai_name or unix_slug resolve cleanly.
        const std::string_view canon_name(arena.data() + seat->name_off, seat->name_len);
        const std::string canon_copy(canon_name);
        auto [po, pl] = intern(canon_copy);
        auto [co, cl] = intern(g.capability);
        indexed_grants.push_back(IndexedGrant{po, pl, co, cl});
    }

    if (!local_refs.empty()) {
        if (out_refusals) *out_refusals = local_refs;
        return {false, local_refs.front().code, local_refs.front().detail};
    }

    std::sort(indexed_grants.begin(), indexed_grants.end(), [&](const IndexedGrant& a, const IndexedGrant& b) {
        const std::string_view pa(arena.data() + a.prin_off, a.prin_len);
        const std::string_view pb(arena.data() + b.prin_off, b.prin_len);
        if (pa != pb) return pa < pb;
        return std::string_view(arena.data() + a.cap_off, a.cap_len) <
               std::string_view(arena.data() + b.cap_off, b.cap_len);
    });
    indexed_grants.erase(
        std::unique(indexed_grants.begin(), indexed_grants.end(), [&](const IndexedGrant& a, const IndexedGrant& b) {
            return std::string_view(arena.data() + a.prin_off, a.prin_len) ==
                       std::string_view(arena.data() + b.prin_off, b.prin_len) &&
                   std::string_view(arena.data() + a.cap_off, a.cap_len) ==
                       std::string_view(arena.data() + b.cap_off, b.cap_len);
        }),
        indexed_grants.end());

    arena_ = std::move(arena);
    seats_ = std::move(seats);
    grants_ = std::move(indexed_grants);
    return {true, {}, {}};
}

bool SeatCapabilityGate::seat_role(std::string_view principal, wall::SeatRole& out_role,
                                   std::uint32_t* out_uid) const noexcept {
    if (principal.empty()) return false;
    auto it = std::lower_bound(seats_.begin(), seats_.end(), principal,
                               [this](const IndexedSeat& s, std::string_view key) {
                                   return sv(s.name_off, s.name_len) < key;
                               });
    if (it != seats_.end() && sv(it->name_off, it->name_len) == principal) {
        out_role = it->role;
        if (out_uid) *out_uid = it->uid;
        return true;
    }
    for (const IndexedSeat& s : seats_) {
        if (s.slug_len > 0 && sv(s.slug_off, s.slug_len) == principal) {
            out_role = s.role;
            if (out_uid) *out_uid = s.uid;
            return true;
        }
    }
    return false;
}

bool SeatCapabilityGate::granted(std::string_view principal, std::string_view capability) const noexcept {
    if (principal.empty() || capability.empty()) return false;
    std::string_view canon = principal;
    wall::SeatRole role = wall::SeatRole::ai;
    auto sit = std::lower_bound(seats_.begin(), seats_.end(), principal,
                                [this](const IndexedSeat& s, std::string_view key) {
                                    return sv(s.name_off, s.name_len) < key;
                                });
    if (sit != seats_.end() && sv(sit->name_off, sit->name_len) == principal) {
        role = sit->role;
        canon = sv(sit->name_off, sit->name_len);
    } else {
        bool found = false;
        for (const IndexedSeat& s : seats_) {
            if (s.slug_len > 0 && sv(s.slug_off, s.slug_len) == principal) {
                role = s.role;
                canon = sv(s.name_off, s.name_len);
                found = true;
                break;
            }
        }
        if (!found) return false;
    }

    if (role == wall::SeatRole::admin) {
        // First configured AI is admin seat; admin holds core admin capabilities unless invalid syntax.
        if (capability == "admin" || capability == "jobs.unwalled" || capability == "reserve.set" ||
            capability == "fleet.run" || capability == "users.manage" || capability == "users.launch_as_owner") {
            return true;
        }
    } else if (is_admin_only_capability(capability)) {
        return false;
    }

    auto git = std::lower_bound(
        grants_.begin(), grants_.end(), std::pair<std::string_view, std::string_view>{canon, capability},
        [this](const IndexedGrant& g, const std::pair<std::string_view, std::string_view>& key) {
            const std::string_view gp = sv(g.prin_off, g.prin_len);
            if (gp != key.first) return gp < key.first;
            return sv(g.cap_off, g.cap_len) < key.second;
        });
    return git != grants_.end() && sv(git->prin_off, git->prin_len) == canon &&
           sv(git->cap_off, git->cap_len) == capability;
}

}  // namespace nexus::app::users
