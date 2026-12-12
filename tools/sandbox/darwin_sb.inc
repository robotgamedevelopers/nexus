static const char k_darwin_sb_0[] = R"SB(;; nova-sandbox: the darwin sandbox-exec profile, as a template (profile.go fills it).
;;
;; The filled text goes to sandbox-exec inline with -p, so no profile file exists to be
;; replaced or left behind. Caller paths arrive as -D NAME=<path> and are read back as
;; (param "NAME"); a param the text names and the caller does not pass fails to compile
;; (exit 65) rather than weakening the wall. The ancestor and link literals are the only
;; paths written into the text, which is why a path with a quote, backslash or paren is
;; refused.
;;
;; A line holding only a marker is replaced:
;;   @@SYSTEMROOTS@@ read on each of darwinRoots (profile.go): the system's read-only roots
;;   @@OPTROOTS@@   read on the active developer directory, when it is outside the roots
;;   @@ANCESTORS@@  stat only (file-read-metadata) on every proper ancestor of every
;;                  granted path: without it mkdir and stat by absolute path die at
;;                  /private or /Users. Listing stays denied.
;;   @@READS@@      read on each --read, and on the caller's symlink spellings
;;   @@WRITES@@     read+write on each --write, and network-outbound there: the only
;;                  unix-socket reach is a socket inside a --write, and none at all
;;                  when the caller named an outer wall (outer.go: an AI's grants)
;;   @@NET@@        IP-only outbound plus the DNS socket; under --net-deny only the
;;                  --net-allow ports. Never (allow network*), which would grant every
;;                  unix socket on the machine.
;;   @@DENIES@@     each --deny, last so it wins over every grant above: no read,
;;                  write, exec or socket there, even inside a --read or --write;
;;                  then each --deny-sockets: no unix socket there, its files as granted

(version 1)
;; The default deny does not report: with a reporting deny a large walled binary was
;; measured to hang on cold starts, its denied thread waiting on a violation report.
;; The deny itself is the same.
(deny default (with no-report))

;; exec and signal are two clauses: folding them into one applies the target filter
;; to the exec too and denies it (execvp: Operation not permitted, exit 71).
(allow process-exec* process-fork)
(allow signal (target self) (target children))

(allow sysctl-read)

;; mach-lookup is narrowed to the services ordinary commands need, measured by growing
;; the set until a shell, git, curl to an https name, node and `go mod download` ran:
;;   opendirectoryd.libinfo  getpwuid(3) and getaddrinfo(3)
;;   SecurityServer          TLS trust evaluation (curl)
;;   system.logger           os_log(3), which libsystem calls on many paths
;;   trustd.agent            SecTrustEvaluateWithError, which Go's crypto/x509 calls
;; An unqualified (allow mach-lookup) was measured to let pbpaste read the clipboard;
;; under this set it fails. `launchctl print system` and `security list-keychains`
;; (file names only, no secret) still answer under it.)SB";
static const char k_darwin_sb_1[] = R"SB(
(allow mach-lookup
  (global-name "com.apple.system.opendirectoryd.libinfo")
  (global-name "com.apple.SecurityServer")
  (global-name "com.apple.system.logger")
  (global-name "com.apple.trustd.agent"))

;; The symlinks macOS keeps in / are granted as literals on the link, not subpaths on
;; their targets. Without them `cat /etc/hosts` is denied and /bin/sh dies opening
;; /private/var/select/sh. The xcode-select link is how the /usr/bin compiler and git
;; shims find the developer directory.
(allow file-read* (literal "/") (literal "/etc") (literal "/tmp") (literal "/var"))
(allow file-read* (literal "/var/db/xcode_select_link") (literal "/private/var/db/xcode_select_link"))

;; Reads are an allow-list, never a deny-list (owner, 2026-11-30: "file access only by whitelist, not
;; blacklist"). The system roots are the parts of /System and /Library a program needs, never the whole: /System
;; holds /System/Volumes/Data, the data volume with every home directory under it (/System/Volumes/Data/Users is
;; /Users by firmlink), and /Library holds the machine's TCC database, Bluetooth and Spotlight state. A walk from /
;; (find /, ls -R /) lists / and stops at the first directory below it: /Users, /Volumes, /Library and /System are
;; denied by this profile before macOS's privacy check (TCC) is ever asked, so it never puts up a prompt
;; (2026-11-30: an AI's find / put up "access your Apple Music" on the owner's screen). The stat-only literals let a
;; path through them be resolved without listing them. models/ProcessWall.tla is the model, darwinRoots in
;; profile.go the same list (profile_test.go holds the two together).
@@SYSTEMROOTS@@
(allow file-read-metadata (literal "/System") (literal "/System/Volumes") (literal "/System/Volumes/Preboot")
  (literal "/Library") (literal "/opt") (literal "/private") (literal "/private/var") (literal "/private/var/db"))
@@OPTROOTS@@

@@ANCESTORS@@

@@READS@@

@@WRITES@@

(allow file-write* (literal "/dev/null") (literal "/dev/tty"))

@@NET@@

@@DENIES@@
)SB";
