// Pure policy engine for Engine Layer A4: slug/UID/group validation, roster partitioning,
// OS user creation plans (macOS dscl/sysadminctl, Linux groupadd/useradd), sudoers generation,
// and pre-flight validation of launch_as before privilege drop and Engine A5 Wall entry.
#include "internal.h"

#include <algorithm>
#include <cctype>
#include <set>

namespace nexus::app::users {
namespace detail {

std::string trim_slashes(std::string p) {
    while (p.size() > 1 && p.back() == '/') p.pop_back();
    return p;
}

bool under_dir(const std::string& path, const std::string& dir) {
    const std::string p = trim_slashes(path);
    const std::string d = trim_slashes(dir);
    if (p.empty() || d.empty()) return false;
    if (d == "/") return p[0] == '/';
    return p == d || (p.size() > d.size() && p.compare(0, d.size(), d) == 0 && p[d.size()] == '/');
}

std::string owner_ace(const std::string& owner_user) {
    return "user:" + owner_user +
           " allow list,add_file,search,delete,add_subdirectory,delete_child,readattr,writeattr,"
           "readextattr,writeextattr,readsecurity,writesecurity,chown,read,write,append,execute,"
           "file_inherit,directory_inherit";
}

bool has_dotdot_segment(const std::string& path) {
    if (path == "..") return true;
    if (path.find("/../") != std::string::npos) return true;
    if (path.size() >= 3 && path.compare(0, 3, "../") == 0) return true;
    if (path.size() >= 3 && path.compare(path.size() - 3, 3, "/..") == 0) return true;
    return false;
}

bool is_forbidden_home_root(const std::string& raw, const std::string& owner_home) {
    const std::string d = trim_slashes(raw);
    if (d.empty() || d[0] != '/' || has_dotdot_segment(d)) return true;
    static const char* const kRoots[] = {
        "/", "/Users", "/Users/Shared", "/Volumes", "/Library", "/System", "/home",
        "/var", "/var/lib", "/tmp", "/private", "/private/tmp", "/private/var",
        "/etc", "/usr", "/bin", "/sbin",
    };
    for (const char* r : kRoots) {
        if (d == r) return true;
    }
    if (!owner_home.empty() && under_dir(d, owner_home)) return true;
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
    };
    for (const char* r : kReserved) {
        if (s == r) return true;
    }
    return false;
}

std::string ascii_lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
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

bool is_privileged_group(const std::string& group) {
    const std::string g = ascii_lower(group);
    static const char* const kPriv[] = {
        "root", "wheel", "sudo", "admin", "adm", "docker", "staff",
        "operator", "shadow", "disk", "kmem", "sys", "lpadmin", "netdev",
    };
    for (const char* p : kPriv) {
        if (g == p) return true;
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
        detail::has_dotdot_segment(runtime) || users.empty()) {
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

    // Owner ACL FIRST before chown so owner never loses access, then strict 0700 (AIUser.tla PersonKeeps).
    for (const std::string& dir : {spec.home_dir, spec.tmp_dir}) {
        if (spec.os == wall::TargetOS::macos) {
            plan.acl_commands.push_back({"/bin/chmod", "-R", "+a", detail::owner_ace(spec.owner_user), dir});
        } else {
            plan.acl_commands.push_back({"/usr/bin/setfacl", "-R", "-m",
                                         "u:" + spec.owner_user + ":rwX,d:u:" + spec.owner_user + ":rwX", dir});
        }
        plan.acl_commands.push_back({"/usr/sbin/chown", "-R", spec.slug + ":" + spec.slug, dir});
        plan.acl_commands.push_back({"/bin/chmod", "0700", dir});
        plan.acl_commands.push_back({"/bin/chmod", "-R", "go-rwx", dir});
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

}  // namespace nexus::app::users
