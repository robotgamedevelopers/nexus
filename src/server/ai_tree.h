// The folder walk of the switch-over (docs/ai-users.md, "The switch-over"): an AI's folders made its Unix user's, with
// the person's ACL, or taken back, run as root through the person's sudo as `nexus-server ai-tree <op> ...`.
//
// Root changing owners in a tree that someone else can write is the classic way to root: a name swapped for a link
// between the look and the change makes root change the file the link names (/etc/pam.d/sudo, a launch daemon). So the
// walk never changes anything by name. It opens each directory from the one above it by descriptor, never following a
// link (O_NOFOLLOW), from "/" down to the folder itself; it reads each object it reaches through the descriptor it
// opened (fstat), and changes only that (fchown, fchmod, the ACL by descriptor). It touches:
//   - directories and regular files only: a link, a pipe, a socket or a device is left as it is, and named;
//   - a regular file with one name only (one link): a file with more is also a name elsewhere (a cache's, or a system
//     file someone linked in), and root changing it would change that file too;
//   - objects on the folder's own file system (a mount inside it is not walked);
//   - objects owned by one of the order's owners (the person or the AI's user): a file of root's or of another user's
//     in the folder is left as it is, and named.
// What is skipped is named in the result; the walk goes on. An object it cannot change fails the walk.
#pragma once

#include <sys/types.h>

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include "server/ai_user.h"

namespace nexus::server::aiuser {

struct TreeOrder {
    TreeOp op = TreeOp::Give;
    uid_t uid = 0;                 // Give, Take: the new owner
    gid_t gid = 0;                 //   and group
    uid_t aceUid = 0;              // Give: the person; Read, Unread: the user
    std::vector<uid_t> owners;     // only objects owned by one of these are changed
};

struct TreeResult {
    std::size_t changed = 0;
    std::vector<std::string> skipped;   // "<path below the folder>: <why>"
    std::string error;                  // why the walk stopped; empty when it went through
};

// For tests: called with the path below the folder (empty: the folder itself) just before each object is opened.
using TreeBeforeOpen = std::function<void(const std::string&)>;

// Walk `dir` (absolute, normalised: no empty, "." or ".." component) and carry out `order`. False with result->error
// when the folder cannot be opened as a directory without following a link, or an object cannot be changed.
bool walkTree(const std::string& dir, const TreeOrder& order, TreeResult* result,
              const TreeBeforeOpen& beforeOpen = {});

// `nexus-server ai-tree ...` (argv after the verb): resolves the names, walks, prints what it changed and skipped.
int treeMain(int argc, char** argv);

} // namespace nexus::server::aiuser
