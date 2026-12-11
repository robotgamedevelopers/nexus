// The switch-over's folder walk (src/server/ai_tree.h, docs/ai-users.md "The switch-over") on real files in a
// directory of the test's own (functional: real files, no root, no other user). Run as the person, with the person as
// both owner and ACL holder (chown to oneself needs no root), it shows what root's walk does and never does:
//   - every directory and regular file gets the ACL first, then the owner, then nothing for others;
//   - a link is never followed: the file or directory it names outside is unchanged, also when the link is planted
//     in the moment between the listing and the open (the swap that makes a by-path chown root's);
//   - a file with two names, a pipe, and an object of an owner the order does not name are left as they are, named;
//   - a folder whose own path holds a link is refused;
//   - give keeps only the person's allow entry and reports the ACL it found; take takes every ACL off again, or puts
//     back the one reported, strips others' write and the set-id bits, takes the AI user's files with more names and
//     removes the AI user's links (never what they point to).

#include <fcntl.h>
#include <membership.h>
#include <sys/acl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>

#include "server/ai_tree.h"

namespace {

using namespace nexus::server::aiuser;

int failures = 0;
#define CHECK(c)                                                                                \
    do {                                                                                        \
        if (!(c)) {                                                                             \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c);          \
            ++failures;                                                                         \
        }                                                                                       \
    } while (0)

void write(const std::string& path, mode_t mode) {
    std::ofstream(path) << "x";
    ::chmod(path.c_str(), mode);
}

mode_t modeOf(const std::string& path) {
    struct stat st {};
    return ::lstat(path.c_str(), &st) == 0 ? static_cast<mode_t>(st.st_mode & 07777) : 0;
}

// Whether the object at path (not following a link) carries an extended ACL entry for uid.
bool hasAce(const std::string& path, uid_t uid) {
    uuid_t uu;
    if (::mbr_uid_to_uuid(uid, uu) != 0) return false;
    acl_t acl = ::acl_get_link_np(path.c_str(), ACL_TYPE_EXTENDED);
    if (acl == nullptr) return false;
    bool found = false;
    acl_entry_t e;
    for (int id = ACL_FIRST_ENTRY; ::acl_get_entry(acl, id, &e) == 0; id = ACL_NEXT_ENTRY) {
        void* q = ::acl_get_qualifier(e);
        if (q != nullptr && ::uuid_compare(*static_cast<uuid_t*>(q), uu) == 0) found = true;
        if (q != nullptr) ::acl_free(q);
    }
    ::acl_free(acl);
    return found;
}

// Whether the object carries an allow entry for the group everyone.
bool hasEveryone(const std::string& path) {
    acl_t acl = ::acl_get_link_np(path.c_str(), ACL_TYPE_EXTENDED);
    if (acl == nullptr) return false;
    ssize_t n = 0;
    char* t = ::acl_to_text(acl, &n);
    const bool found = t != nullptr && std::string(t, static_cast<std::size_t>(n)).find(":everyone:") != std::string::npos;
    if (t != nullptr) ::acl_free(t);
    ::acl_free(acl);
    return found;
}

bool skippedHas(const TreeResult& r, const std::string& part) {
    for (const std::string& s : r.skipped)
        if (s.find(part) != std::string::npos) return true;
    return false;
}

} // namespace

int main() {
    char tmpl[] = "/private/tmp/nexus-ai-tree-test-XXXXXX";
    if (::mkdtemp(tmpl) == nullptr) {
        std::fprintf(stderr, "ai_tree_test: cannot make a directory in /private/tmp\n");
        return 1;
    }
    ::umask(022);
    const std::string base = tmpl, root = base + "/root", out = base + "/out";
    const uid_t me = ::getuid();
    const gid_t myGroup = ::getgid();
    ::mkdir(root.c_str(), 0755);
    ::mkdir((root + "/a").c_str(), 0755);
    ::mkdir((root + "/b").c_str(), 0755);
    ::mkdir(out.c_str(), 0755);
    ::mkdir((out + "/dir").c_str(), 0755);
    write(root + "/a/file", 0644);
    write(root + "/b/file", 0644);
    write(out + "/secret", 0644);
    write(out + "/dir/inside", 0644);
    write(out + "/linked", 0644);
    ::symlink((out + "/secret").c_str(), (root + "/link-to-secret").c_str());
    ::link((out + "/linked").c_str(), (root + "/two-names").c_str());
    ::mkfifo((root + "/pipe").c_str(), 0644);

    TreeOrder give;
    give.op = TreeOp::Give;
    give.uid = me;
    give.gid = myGroup;
    give.aceUid = me;
    give.owners = {me};

    // 1. The walk, with a directory swapped for a link to outside between the listing and the open.
    TreeResult r;
    bool planted = false;
    const bool ok = walkTree(root, give, &r, [&](const std::string& rel) {
        if (rel == "b") {
            ::rename((root + "/b").c_str(), (base + "/b-moved").c_str());
            planted = ::symlink((out + "/dir").c_str(), (root + "/b").c_str()) == 0;
        }
    });
    if (!ok) std::fprintf(stderr, "ai_tree_test: %s\n", r.error.c_str());
    CHECK(ok && planted);
    CHECK(modeOf(root) == 0750 && hasAce(root, me));
    CHECK(modeOf(root + "/a") == 0750 && hasAce(root + "/a", me));
    CHECK(modeOf(root + "/a/file") == 0640 && hasAce(root + "/a/file", me));
    // Nothing outside changed: not the link's target, not the planted link's, not the file with two names.
    CHECK(modeOf(out + "/secret") == 0644 && !hasAce(out + "/secret", me));
    CHECK(modeOf(out + "/dir") == 0755 && !hasAce(out + "/dir", me));
    CHECK(modeOf(out + "/dir/inside") == 0644 && !hasAce(out + "/dir/inside", me));
    CHECK(modeOf(out + "/linked") == 0644 && !hasAce(out + "/linked", me));
    CHECK(skippedHas(r, "link-to-secret: a link") && skippedHas(r, "b: a link"));
    CHECK(skippedHas(r, "two-names: a file with 2 names"));
    CHECK(skippedHas(r, "pipe: not a directory or a regular file"));
    CHECK(r.changed == 3);   // root, a, a/file

    // 2. A folder whose own path holds a link: refused, nothing changed.
    ::symlink(root.c_str(), (base + "/root-link").c_str());
    TreeResult viaLink;
    CHECK(!walkTree(base + "/root-link/a", give, &viaLink) && viaLink.error.find("without following a link") !=
          std::string::npos && viaLink.changed == 0);
    TreeResult relative;
    CHECK(!walkTree(base + "/root/../out", give, &relative) && relative.changed == 0);
    // The folder itself swapped for a link just before it is opened: refused.
    ::mkdir((base + "/top").c_str(), 0755);
    TreeResult swapped;
    CHECK(!walkTree(base + "/top", give, &swapped, [&](const std::string& rel) {
        if (rel.empty()) {
            ::rmdir((base + "/top").c_str());
            ::symlink(out.c_str(), (base + "/top").c_str());
        }
    }));
    CHECK(modeOf(out) == 0755 && !hasAce(out, me));

    // 3. An order naming other owners changes nothing of the person's.
    TreeOrder others = give;
    others.owners = {me + 100000};
    write(root + "/a/later", 0644);
    TreeResult none;
    CHECK(walkTree(root, others, &none) && none.changed == 0 && modeOf(root + "/a/later") == 0644);

    // 4. Take: every ACL off again.
    TreeOrder take;
    take.op = TreeOp::Take;
    take.uid = me;
    take.gid = myGroup;
    take.owners = {me};
    TreeResult back;
    CHECK(walkTree(root, take, &back));
    CHECK(!hasAce(root, me) && !hasAce(root + "/a", me) && !hasAce(root + "/a/file", me));

    // 5. Give keeps only the person's allow entry, and reports the ACL it found; take puts that back, strips others'
    //    write and the set-id bits (mode & 0750), takes the AI user's files with more names, and removes its links.
    const std::string t2 = base + "/t2";
    ::mkdir(t2.c_str(), 0755);
    write(t2 + "/shared", 0644);
    write(t2 + "/wide", 0664);
    write(base + "/elsewhere", 0644);
    CHECK(std::system(("/bin/chmod +a 'group:everyone allow read' '" + t2 + "/shared'").c_str()) == 0);
    CHECK(hasEveryone(t2 + "/shared"));
    TreeResult g2;
    CHECK(walkTree(t2, give, &g2));
    CHECK(!hasEveryone(t2 + "/shared") && hasAce(t2 + "/shared", me));
    CHECK(g2.snapshot.size() == 1 && g2.snapshot[0].first == "shared");
    ::chmod((t2 + "/wide").c_str(), 02777);
    ::symlink((base + "/elsewhere").c_str(), (t2 + "/its-link").c_str());
    ::link((base + "/elsewhere").c_str(), (t2 + "/two").c_str());
    TreeOrder take2 = take;
    take2.userUid = me;
    take2.restore = g2.snapshot;
    TreeResult t2r;
    CHECK(walkTree(t2, take2, &t2r));
    CHECK(hasEveryone(t2 + "/shared") && !hasAce(t2 + "/shared", me));
    CHECK(modeOf(t2 + "/wide") == 0750);
    CHECK(t2r.removedLinks.size() == 1 && t2r.removedLinks[0].first == "its-link" &&
          t2r.removedLinks[0].second == base + "/elsewhere");
    struct stat ls {};
    CHECK(::lstat((t2 + "/its-link").c_str(), &ls) != 0 && modeOf(base + "/elsewhere") == 0640);   // taken via "two"
    CHECK(!skippedHas(t2r, "two"));

    const std::string rm = "/bin/rm -rf '" + base + "'";
    if (std::system(rm.c_str()) != 0) std::fprintf(stderr, "ai_tree_test: could not remove %s\n", base.c_str());
    if (failures != 0) {
        std::fprintf(stderr, "ai_tree_test: %d failed\n", failures);
        return 1;
    }
    std::printf("ai_tree_test: ok\n");
    return 0;
}
