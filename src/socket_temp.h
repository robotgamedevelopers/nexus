#pragma once

#include <cstdlib>
#include <string>

namespace nexus {

// The longest TMPDIR a private directory holding a Unix socket is made under: the length of /tmp's own replacement on
// the fleet's runners (/srv/runner-tmp) and a little more. A socket's address holds 104 bytes (macOS) or 108 (Linux),
// and the tests' deepest sockets already sit close to that below /tmp (a ~/.cache/runner-tmp TMPDIR overflowed them,
// .github/workflows/nightly.yml).
inline constexpr std::size_t kSocketTempMax = 20;

// Where a short-lived private directory holding a Unix socket is made (mkdtemp): TMPDIR on Linux when it is set,
// absolute and short (at most kSocketTempMax bytes, trailing slashes dropped), and /tmp otherwise. A CI runner's jobs
// write only their own directory (Glenn, 2026-12-03: "jobs write only their own work dir"), so the fleet's runners close
// /tmp to them and give them a short TMPDIR of their own (/srv/runner-tmp); a test or a server that names /tmp outright
// is refused there. Apple always gets /tmp: its TMPDIR (/var/folders/..) is too long for a socket's address.
// `tmpdir` is TMPDIR's value as given (null when unset), an argument so a test chooses it. The Linux rule, on its own so
// a test checks it on every platform (tests/build/socket_temp_cases.txt):
inline std::string socketTempRootOnLinux(const char* tmpdir) {
    if (tmpdir == nullptr || tmpdir[0] != '/') return "/tmp";
    std::string root = tmpdir;
    while (root.size() > 1 && root.back() == '/') root.pop_back();
    if (root == "/" || root.size() > kSocketTempMax) return "/tmp";
    return root;
}

inline std::string socketTempRoot(const char* tmpdir) {
#if defined(__APPLE__)
    (void)tmpdir;
    return "/tmp";
#else
    return socketTempRootOnLinux(tmpdir);
#endif
}

// The same, read from this process's TMPDIR.
inline std::string socketTempRoot() { return socketTempRoot(std::getenv("TMPDIR")); }

} // namespace nexus
