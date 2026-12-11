#include "server/ai_tree.h"

#include <dirent.h>
#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>

#if defined(__APPLE__)
#include <membership.h>
#include <sys/acl.h>
#endif

#include "server/ai_user.h"

namespace nexus::server::aiuser {

namespace {

std::string join(const std::string& rel, const std::string& name) { return rel.empty() ? name : rel + "/" + name; }

// The components of an absolute, normalised path; false for anything else.
bool components(const std::string& dir, std::vector<std::string>* out) {
    if (dir.size() < 2 || dir[0] != '/' || dir.back() == '/') return false;
    std::size_t at = 1;
    while (at <= dir.size()) {
        const std::size_t slash = dir.find('/', at);
        const std::string c = dir.substr(at, slash == std::string::npos ? std::string::npos : slash - at);
        if (c.empty() || c == "." || c == "..") return false;
        out->push_back(c);
        if (slash == std::string::npos) break;
        at = slash + 1;
    }
    return true;
}

#if defined(__APPLE__)
constexpr acl_perm_t kFull[] = {ACL_READ_DATA, ACL_WRITE_DATA, ACL_EXECUTE, ACL_DELETE, ACL_APPEND_DATA,
                                ACL_DELETE_CHILD, ACL_READ_ATTRIBUTES, ACL_WRITE_ATTRIBUTES, ACL_READ_EXTATTRIBUTES,
                                ACL_WRITE_EXTATTRIBUTES, ACL_READ_SECURITY, ACL_WRITE_SECURITY, ACL_CHANGE_OWNER};
constexpr acl_perm_t kRead[] = {ACL_READ_DATA, ACL_EXECUTE, ACL_READ_ATTRIBUTES, ACL_READ_EXTATTRIBUTES,
                                ACL_READ_SECURITY};

// The object's extended ACL with every allow entry for `who` taken out, and (add) one put first: full (or read)
// rights, inherited by what a directory gets (file_inherit, directory_inherit).
bool editAce(int fd, bool dir, uid_t who, bool add, bool full, std::string* why) {
    uuid_t uu;
    if (::mbr_uid_to_uuid(who, uu) != 0) {
        *why = "uid " + std::to_string(who) + " has no identity in the directory service";
        return false;
    }
    acl_t acl = ::acl_get_fd_np(fd, ACL_TYPE_EXTENDED);
    if (acl == nullptr) acl = ::acl_init(1);
    if (acl == nullptr) {
        *why = std::string("acl_init: ") + std::strerror(errno);
        return false;
    }
    for (bool again = true; again;) {
        again = false;
        acl_entry_t e;
        for (int id = ACL_FIRST_ENTRY; ::acl_get_entry(acl, id, &e) == 0; id = ACL_NEXT_ENTRY) {
            acl_tag_t tag;
            if (::acl_get_tag_type(e, &tag) != 0 || tag != ACL_EXTENDED_ALLOW) continue;
            void* q = ::acl_get_qualifier(e);
            const bool mine = q != nullptr && ::uuid_compare(*static_cast<uuid_t*>(q), uu) == 0;
            if (q != nullptr) ::acl_free(q);
            if (mine) {
                ::acl_delete_entry(acl, e);
                again = true;
                break;
            }
        }
    }
    bool ok = true;
    if (add) {
        acl_entry_t e;
        acl_permset_t perms;
        acl_flagset_t flags;
        ok = ::acl_create_entry_np(&acl, &e, ACL_FIRST_ENTRY) == 0 && ::acl_set_tag_type(e, ACL_EXTENDED_ALLOW) == 0 &&
             ::acl_set_qualifier(e, uu) == 0 && ::acl_get_permset(e, &perms) == 0 && ::acl_clear_perms(perms) == 0;
        if (ok) {
            if (full) {
                for (acl_perm_t p : kFull) ok = ok && ::acl_add_perm(perms, p) == 0;
            } else {
                for (acl_perm_t p : kRead) ok = ok && ::acl_add_perm(perms, p) == 0;
            }
            ok = ok && ::acl_set_permset(e, perms) == 0 && ::acl_get_flagset_np(e, &flags) == 0 &&
                 ::acl_clear_flags_np(flags) == 0;
            if (ok && dir) {
                ok = ::acl_add_flag_np(flags, ACL_ENTRY_FILE_INHERIT) == 0 &&
                     ::acl_add_flag_np(flags, ACL_ENTRY_DIRECTORY_INHERIT) == 0;
            }
            ok = ok && ::acl_set_flagset_np(e, flags) == 0;
        }
        if (!ok) *why = std::string("cannot build the ACL entry: ") + std::strerror(errno);
    }
    if (ok && ::acl_set_fd_np(fd, acl, ACL_TYPE_EXTENDED) != 0) {
        *why = std::string("acl_set_fd: ") + std::strerror(errno);
        ok = false;
    }
    ::acl_free(acl);
    return ok;
}

bool clearAcl(int fd, std::string* why) {
    acl_t acl = ::acl_init(0);
    if (acl == nullptr) {
        *why = std::string("acl_init: ") + std::strerror(errno);
        return false;
    }
    const bool ok = ::acl_set_fd_np(fd, acl, ACL_TYPE_EXTENDED) == 0;
    if (!ok) *why = std::string("acl_set_fd: ") + std::strerror(errno);
    ::acl_free(acl);
    return ok;
}
#else
bool editAce(int, bool, uid_t, bool, bool, std::string* why) {
    *why = "the switch-over's ACLs are built for macOS only (docs/ai-users.md)";
    return false;
}
bool clearAcl(int, std::string* why) {
    *why = "the switch-over's ACLs are built for macOS only (docs/ai-users.md)";
    return false;
}
#endif

// Carry out the order on one object, by its descriptor. The person's ACL before the owner (PersonKeeps).
bool apply(int fd, const struct stat& st, const TreeOrder& o, std::string* why) {
    const bool dir = S_ISDIR(st.st_mode);
    switch (o.op) {
        case TreeOp::Give: {
            if (!editAce(fd, dir, o.aceUid, true, true, why)) return false;
            if (::fchown(fd, o.uid, o.gid) != 0) {
                *why = std::string("fchown: ") + std::strerror(errno);
                return false;
            }
            struct stat now {};
            if (::fstat(fd, &now) != 0 || ::fchmod(fd, static_cast<mode_t>(now.st_mode & 01770)) != 0) {
                *why = std::string("fchmod: ") + std::strerror(errno);
                return false;
            }
            return true;
        }
        case TreeOp::Take:
            if (::fchown(fd, o.uid, o.gid) != 0) {
                *why = std::string("fchown: ") + std::strerror(errno);
                return false;
            }
            return clearAcl(fd, why);
        case TreeOp::Read: return editAce(fd, dir, o.aceUid, true, false, why);
        case TreeOp::Unread: return editAce(fd, dir, o.aceUid, false, false, why);
    }
    return false;
}

struct Walker {
    const TreeOrder& order;
    TreeResult* result;
    const TreeBeforeOpen& beforeOpen;
    dev_t dev = 0;

    bool owned(const struct stat& st) const {
        return std::find(order.owners.begin(), order.owners.end(), st.st_uid) != order.owners.end();
    }

    // The object open as fd (a directory or a regular file, as fstat says), reached as rel.
    bool visit(int fd, const struct stat& st, const std::string& rel) {
        const std::string shown = rel.empty() ? "." : rel;
        if (st.st_dev != dev) {
            result->skipped.push_back(shown + ": on another file system (not walked)");
            return true;
        }
        if (!owned(st)) {
            result->skipped.push_back(shown + ": owned by uid " + std::to_string(st.st_uid) + ", not the person's "
                                      "or the AI user's (left as it is, and nothing under it walked)");
            return true;
        } else if (S_ISREG(st.st_mode) && st.st_nlink != 1) {
            result->skipped.push_back(shown + ": a file with " + std::to_string(st.st_nlink) + " names (left as it "
                                      "is: changing it would change it everywhere it is named)");
            return true;
        } else {
            std::string why;
            if (!apply(fd, st, order, &why)) {
                result->error = shown + ": " + why;
                return false;
            }
            ++result->changed;
        }
        if (!S_ISDIR(st.st_mode)) return true;
        const int listFd = ::dup(fd);
        DIR* d = listFd >= 0 ? ::fdopendir(listFd) : nullptr;
        if (d == nullptr) {
            if (listFd >= 0) ::close(listFd);
            result->error = shown + ": cannot list it: " + std::strerror(errno);
            return false;
        }
        std::vector<std::string> names;
        while (struct dirent* e = ::readdir(d)) {
            const std::string n = e->d_name;
            if (n != "." && n != "..") names.push_back(n);
        }
        ::closedir(d);
        std::sort(names.begin(), names.end());
        for (const std::string& n : names) {
            const std::string childRel = join(rel, n);
            if (beforeOpen) beforeOpen(childRel);
            // O_NOFOLLOW: a name that is a link now fails here (ELOOP), whatever it was a moment ago; O_NONBLOCK: a
            // pipe never holds the walk.
            const int child = ::openat(fd, n.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
            if (child < 0) {
                if (errno == ELOOP || errno == EMLINK) {
                    result->skipped.push_back(childRel + ": a link (left as it is)");
                } else if (errno == ENOENT) {
                    result->skipped.push_back(childRel + ": gone while the walk ran");
                } else {
                    result->skipped.push_back(childRel + ": cannot open it: " + std::strerror(errno));
                }
                continue;
            }
            struct stat cs {};
            if (::fstat(child, &cs) != 0) {
                ::close(child);
                result->error = childRel + ": fstat: " + std::strerror(errno);
                return false;
            }
            bool ok = true;
            if (S_ISDIR(cs.st_mode) || S_ISREG(cs.st_mode)) {
                ok = visit(child, cs, childRel);
            } else {
                result->skipped.push_back(childRel + ": not a directory or a regular file (left as it is)");
            }
            ::close(child);
            if (!ok) return false;
        }
        return true;
    }
};

uid_t uidOf(const std::string& name, bool* ok) {
    const struct passwd* pw = ::getpwnam(name.c_str());
    *ok = *ok && pw != nullptr;
    return pw != nullptr ? pw->pw_uid : 0;
}

} // namespace

bool walkTree(const std::string& dir, const TreeOrder& order, TreeResult* result, const TreeBeforeOpen& beforeOpen) {
    std::vector<std::string> parts;
    if (!components(dir, &parts)) {
        result->error = dir + " is not an absolute, normalised path (no empty, \".\" or \"..\" part)";
        return false;
    }
    // From "/" down, each directory opened from the one above, never through a link: a folder whose path has a link
    // in it (or is one) is refused, whatever the link names.
    int fd = ::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) {
        result->error = std::string("cannot open /: ") + std::strerror(errno);
        return false;
    }
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i + 1 == parts.size() && beforeOpen) beforeOpen("");
        const int next = ::openat(fd, parts[i].c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        const int err = errno;
        ::close(fd);
        if (next < 0) {
            result->error = "cannot open " + dir + " without following a link (at \"" + parts[i] + "\"): " +
                            std::strerror(err);
            return false;
        }
        fd = next;
    }
    struct stat st {};
    if (::fstat(fd, &st) != 0 || !S_ISDIR(st.st_mode)) {
        ::close(fd);
        result->error = dir + " is not a directory";
        return false;
    }
    Walker w{order, result, beforeOpen, st.st_dev};
    const bool ok = w.visit(fd, st, "");
    ::close(fd);
    return ok;
}

int treeMain(int argc, char** argv) {
    auto usage = [] {
        std::fprintf(stderr, "usage: nexus-server ai-tree give <user> <person> <dir> | take <user> <person> <group> "
                             "<dir> | read <user> <person> <dir> | unread <user> <person> <dir>\n"
                             "  run as root by `nexus-server ai-user switch` and `back` (docs/ai-users.md)\n");
        return 2;
    };
    if (argc < 4) return usage();
    const std::string op = argv[0], user = argv[1], person = argv[2];
    TreeOrder o;
    if (op == "give") o.op = TreeOp::Give;
    else if (op == "take") o.op = TreeOp::Take;
    else if (op == "read") o.op = TreeOp::Read;
    else if (op == "unread") o.op = TreeOp::Unread;
    else return usage();
    if (argc != (o.op == TreeOp::Take ? 5 : 4)) return usage();
    const std::string dir = argv[argc - 1];
    bool ok = true;
    const uid_t userUid = uidOf(user, &ok), personUid = uidOf(person, &ok);
    if (!ok || userUid == 0 || personUid == 0 || userUid == personUid) {
        std::fprintf(stderr, "nexus-server: ai-tree: %s and %s must be two users of this machine, neither root\n",
                     user.c_str(), person.c_str());
        return 2;
    }
    o.owners = {userUid, personUid};
    if (o.op == TreeOp::Give) {
        const struct passwd* pw = ::getpwnam(user.c_str());
        o.uid = userUid;
        o.gid = pw->pw_gid;   // the AI user's private group (gid = uid)
        o.aceUid = personUid;
    } else if (o.op == TreeOp::Take) {
        const struct group* gr = ::getgrnam(argv[3]);
        if (gr == nullptr) {
            std::fprintf(stderr, "nexus-server: ai-tree: there is no group %s\n", argv[3]);
            return 2;
        }
        o.uid = personUid;
        o.gid = gr->gr_gid;
    } else {
        o.aceUid = userUid;
        o.owners = {personUid};
    }
    TreeResult r;
    const bool walked = walkTree(dir, o, &r);
    for (const std::string& s : r.skipped) std::fprintf(stderr, "nexus-server: ai-tree: skipped %s\n", s.c_str());
    if (!walked) {
        std::fprintf(stderr, "nexus-server: ai-tree: %s %s stopped after %zu changed: %s\n", op.c_str(), dir.c_str(),
                     r.changed, r.error.c_str());
        return 1;
    }
    std::printf("ai-tree %s %s: %zu changed, %zu left as they were\n", op.c_str(), dir.c_str(), r.changed,
                r.skipped.size());
    return 0;
}

} // namespace nexus::server::aiuser
