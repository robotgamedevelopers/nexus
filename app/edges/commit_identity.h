// Commit identities read from raw object bytes (app/edges, layer A12).
//
// Who authored and committed a commit is what its object's header says, byte for byte: the `author` and `committer`
// lines GitHub and every remote read. Formatted output (git log --format, rev-list --format, --pretty=raw) is not
// that: git re-encodes the whole buffer from the commit's `encoding` header first (IBM037 turns the idents into
// nothing it can parse, and %ae comes back empty), and anything read through a job's log ring keeps only its last
// 64 KiB. This module reads the objects themselves and parses the header as bytes.
//
//   - The commit set comes from plain `git rev-list` (no --format), written to a file, and must have exactly the
//     count `git rev-list --count` gives for the same arguments.
//   - Each object comes from `git cat-file --batch`, written to a file with no size cap; nothing passes through the
//     job log ring or the redactor.
//   - Each object must be a commit, and its SHA-1 must hash back from its bytes ("commit <len>\0<bytes>").
//   - The header must hold exactly one author and one committer line, each `Name <email> <seconds> <+|-hhmm>`, no NUL
//     anywhere, and no `encoding` other than none or UTF-8.
//   - Co-authored-by lines are returned too, raw and parsed: every line of the message whose key is Co-authored-by (any
//     case), not only git's last trailer paragraph, since over-matching is safe for a guard. A following line whose
//     first byte is a git space (SP, HT or CR: git's sane_ctype; trailer.c:1010 in git 2.53.0) is joined onto it
//     exactly as git's unfold_value does, so the value is the one git's trailer parser reports.
//   - The push guard's rule (names_guarded_address) compares in identity_match_form: ASCII lower case, every byte
//     0x00-0x20 and 0x7f removed. Author and committer emails must differ from each guarded address; a Co-authored-by
//     value must not contain one anywhere. A GitHub noreply entry (login@users.noreply.github.com, with or without an
//     "<id>+") stands for the login and matches both forms; an entry with an id also stands for that id, which GitHub
//     credits to the account whatever login follows it, so any "<id>+...@users.noreply.github.com" matches; ids are
//     compared as numbers, leading zeros dropped ("012345678+" is id 12345678; all zeros is 0), in every role. This rule
//     is app/edges' own: the fleet's commit guards (tools/config/guard.go, nova-fleet) are separate code and are being
//     brought level separately.
//
// Any departure refuses with Code::invalid; the caller learns nothing it could mistake for a clean read.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "edges/edges.h"

namespace nexus::app::edges {

struct GitIdent {
    std::string name;
    std::string email;
    std::int64_t when = 0;
    std::string tz;  // "+hhmm" or "-hhmm"
};

struct CoAuthorTrailer {
    std::string raw;       // the value after "Co-authored-by:", continuation lines joined as git does, trimmed
    std::string name;      // set only when well_formed
    std::string email;
    bool well_formed = false;  // raw is exactly `Name <email>`: one '<', one '>' last, email non-empty without blanks
};

struct CommitIdentity {
    std::string sha;
    GitIdent author;
    GitIdent committer;
    std::vector<CoAuthorTrailer> co_authors;
};

// Lower-case hex SHA-1 of bytes.
[[nodiscard]] std::string sha1_hex(std::string_view bytes);

// Parses the value of an author/committer header line: `Name <email> <seconds> <+|-hhmm>`.
[[nodiscard]] Status parse_git_ident(std::string_view value, GitIdent& out);

// Parses one commit object's bytes (what cat-file prints after its "<sha> commit <size>" line) and checks that
// SHA-1("commit <size>\0" + body) is sha.
[[nodiscard]] Status parse_commit_object(const std::string& sha, std::string_view body, CommitIdentity& out);

// Parses a `git cat-file --batch` stream that must answer exactly the requested SHAs, in order, each a commit.
[[nodiscard]] Status parse_cat_file_batch(const std::vector<std::string>& shas, std::string_view stream,
                                          std::vector<CommitIdentity>& out);

// ASCII lower case with every byte 0x00-0x20 and 0x7f removed: the form guarded addresses are matched in, so no fold,
// blank, control byte or case can split an address.
[[nodiscard]] std::string identity_match_form(std::string_view s);

// True when id names one of guarded: author or committer email equal to it, or any Co-authored-by value containing
// it, all in identity_match_form. out_guarded is the matched address in that form; out_role author, committer or
// co-author.
[[nodiscard]] bool names_guarded_address(const CommitIdentity& id, const std::vector<std::string>& guarded,
                                         std::string& out_guarded, std::string& out_role);

// How to run git for the reads: walled through the job manager like every engine git command, but with stdout sent
// to a file in the store (by /bin/sh redirection), never into the job's log ring.
struct CommitIdentityRunner {
    JobManager* jobs = nullptr;
    Clock* clock = nullptr;
    std::string principal;
    std::string session_id;
    std::string git_path;               // exact absolute path
    std::string shell_path = "/bin/sh";  // exact absolute path
    WallSpec wall;
    std::vector<std::string> env;
    std::int64_t deadline_seconds = 300;
};

// Runs `git --git-dir=<store_dir> <args>` (stdin /dev/null) with its stdout written to a file in store_dir, never the
// job's log ring, and returns those bytes whole. For any engine read whose output has no size bound (ref listings).
// stdin_bytes, when not empty, is written to a file in store_dir and given to git as its standard input.
[[nodiscard]] Status run_git_capture(const CommitIdentityRunner& runner, const std::string& store_dir,
                                     const std::string& op, const std::vector<std::string>& args,
                                     std::string& out_bytes, const std::string& stdin_bytes = {});

// Reads the identities of exactly these commits from the GIT_DIR store_dir (which must be writable by the job: the
// request and answer files live there for the duration of the call).
[[nodiscard]] Status read_commit_identities(const CommitIdentityRunner& runner, const std::string& store_dir,
                                            const std::vector<std::string>& shas, std::vector<CommitIdentity>& out);

// Lists `rev-list <revs>` in store_dir (revs: 40-hex SHAs and "--not" only), checks its count against
// `rev-list --count <revs>`, and reads every listed commit's identity. out.size() is that count.
[[nodiscard]] Status list_commit_identities(const CommitIdentityRunner& runner, const std::string& store_dir,
                                            const std::vector<std::string>& revs, std::vector<CommitIdentity>& out);

}  // namespace nexus::app::edges
