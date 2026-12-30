// PORTS row 51 (v1 1.0.72, #1979, main 4b7ce7a85): driver stderr never lands in a retirement notice after a server
// swap; partial log lines are drained before the swap's and the rollback's exec.
//
// Replays tests/fixtures/v1-parity/row-51 (see its README) through row51_binding.h and compares every byte:
//   whole_lines.tsv    the line gatherer, step by step
//   append_lines.tsv   one writer request per ready line
//   shared_stderr.tsv  one child process per case: its descriptor 2 is shared with a fake adopted driver (a raw
//                      write(2) of a whole line, as a driver's own stderr is), the swapped image writes through stdio
//                      in fragments, drains, and ends as an exec does (_exit, no atexit). Every byte the shared
//                      destination got must equal `expect`: the driver's line never inside the image's line.
//                      Run on a pipe (v1's relay) and, where the binding says so, on an O_APPEND regular file (v2's
//                      destination: the core spawns the engine with its own stderr, boot.log, core/supervisor/peer.cpp
//                      start_side; drivers inherit it, app/drivers/process_posix.cpp spawn).
//
// No clock, no sockets, no network. Usage: row51_test <fixture dir> [scratch dir]. Exit 0 every case matched; 1 a case
// failed or the binding is missing (each case says MISSING); 2 the fixture could not be read.

#include "row51_binding.h"

#include "../common/v1_check.h"

#if defined(_WIN32)
#include <cstdio>
int main() {
    std::printf("SKIP row51: POSIX descriptors only\n");
    return 0;
}
#else

#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace {

// \n \t \\ escapes, and {c*N}: N copies of the one character c.
std::string unescape(const std::string& in) {
    std::string out;
    for (std::size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '\\' && i + 1 < in.size()) {
            const char c = in[++i];
            out += c == 'n' ? '\n' : c == 't' ? '\t' : c;
        } else if (in[i] == '{' && i + 3 < in.size() && in[i + 2] == '*') {
            const std::size_t close = in.find('}', i);
            const long n = std::strtol(in.substr(i + 3, close - i - 3).c_str(), nullptr, 10);
            out.append(static_cast<std::size_t>(n), in[i + 1]);
            i = close;
        } else {
            out += in[i];
        }
    }
    return out;
}

std::string show(const std::string& s) {
    std::string out;
    std::size_t run = 0;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (i + 1 < s.size() && s[i + 1] == s[i]) { ++run; continue; }
        if (run >= 8) out += "{" + std::string(1, s[i]) + "*" + std::to_string(run + 1) + "}";
        else for (std::size_t k = 0; k <= run; ++k) out += s[i] == '\n' ? std::string("\\n") : std::string(1, s[i]);
        run = 0;
    }
    return "\"" + out + "\"";
}

// Rows of a fixture file, by case, in file order; fields split on tabs and unescaped.
using Rows = std::vector<std::pair<std::string, std::vector<std::string>>>;
bool readRows(const std::string& path, Rows& rows) {
    std::ifstream f(path);
    if (!f) return false;
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> fields;
        std::size_t start = 0;
        for (;;) {
            const std::size_t tab = line.find('\t', start);
            fields.push_back(unescape(line.substr(start, tab == std::string::npos ? std::string::npos : tab - start)));
            if (tab == std::string::npos) break;
            start = tab + 1;
        }
        const std::string name = fields.front();
        fields.erase(fields.begin());
        rows.emplace_back(name, fields);
    }
    return true;
}

std::vector<std::string> caseOrder(const Rows& rows) {
    std::vector<std::string> order;
    for (const auto& [name, f] : rows) if (order.empty() || order.back() != name) order.push_back(name);
    return order;
}

void verdict(const std::string& group, const std::string& name, const std::string& why) {
    v1p::Case c(group + "/" + name);
    if (!row51::kPresent) {
        CHECK_V1(false, std::string("MISSING: ") + row51::kBinding);
    } else if (CHECK_V1(why.empty(), why)) {
        std::printf("ok      %s/%s\n", group.c_str(), name.c_str());
    }
}

void wholeLines(const Rows& rows) {
    for (const std::string& name : caseOrder(rows)) {
        row51::Gatherer g;
        std::string why;
        int step = 0;
        for (const auto& [n, f] : rows) {
            if (n != name) continue;
            ++step;
            const std::string& op = f.at(0);
            const std::string input = f.size() > 1 ? f[1] : std::string();
            const std::string want = f.size() > 2 ? f[2] : std::string();
            const std::string got = op == "take" ? g.take(input) : g.rest();
            if (why.empty() && got != want) {
                why = "step " + std::to_string(step) + " " + op + ": want " + show(want) + ", got " + show(got);
            }
        }
        verdict("whole_lines", name, why);
    }
}

void appendLines(const Rows& rows) {
    for (const auto& [name, f] : rows) {
        const std::string& input = f.at(0);
        const bool refuse = f.at(1) == "refuse";
        const bool wantResult = f.at(2) == "true";
        const std::vector<std::string> want(f.begin() + 3, f.end());
        std::vector<std::string> calls;
        const bool result = row51::append_lines(input, [&](std::string_view line) {
            calls.emplace_back(line);
            return !refuse;
        });
        std::string why;
        if (result != wantResult) why = std::string("result ") + (result ? "true" : "false");
        if (calls != want) {
            std::string seen;
            for (const auto& c : calls) seen += " " + show(c);
            why += (why.empty() ? "" : "; ") + std::string("requests were") + (seen.empty() ? " none" : seen);
        }
        verdict("append_lines", name, why);
    }
}

// One case in a child of its own: descriptor 2 (and 1 with share_stdout) on `dest`; the child ends as an exec does.
int runChild(const std::vector<std::vector<std::string>>& ops, int dest) {
    if (::dup2(dest, STDERR_FILENO) < 0) return 3;
    for (const auto& f : ops) if (f.at(0) == "share_stdout" && ::dup2(dest, STDOUT_FILENO) < 0) return 3;
    ::close(dest);
    for (const auto& f : ops) {
        const std::string& op = f.at(0);
        const std::string bytes = f.size() > 1 ? f[1] : std::string();
        if (op == "gather") {
            row51::gather_shared_stderr();
        } else if (op == "stdio" || op == "stdout") {
            std::FILE* s = op == "stdio" ? stderr : stdout;
            if (std::fwrite(bytes.data(), 1, bytes.size(), s) != bytes.size() || std::fflush(s) != 0) return 3;
        } else if (op == "driver") {
            if (::write(STDERR_FILENO, bytes.data(), bytes.size()) != static_cast<ssize_t>(bytes.size())) return 3;
        } else if (op == "drain") {
            row51::drain_before_exec();
        }
    }
    return 0;
}

std::string runCase(const std::vector<std::vector<std::string>>& ops, bool onFile, const std::string& scratch,
                    std::string& why) {
    std::string observed;
    int ends[2] = {-1, -1};
    std::string path;
    if (onFile) {
        char tmpl[4096];
        std::snprintf(tmpl, sizeof tmpl, "%s/row51-XXXXXX", scratch.c_str());
        const int fd = ::mkstemp(tmpl);
        if (fd < 0) { why = "cannot make a scratch file"; return {}; }
        path = tmpl;
        ::close(fd);
        ends[1] = ::open(path.c_str(), O_WRONLY | O_APPEND);
    } else if (::pipe(ends) != 0) {
        why = "cannot make a pipe";
        return {};
    }
    std::fflush(stdout);
    std::fflush(stderr);
    const pid_t pid = ::fork();
    if (pid == 0) {
        if (ends[0] >= 0) ::close(ends[0]);
        ::_exit(runChild(ops, ends[1]));
    }
    ::close(ends[1]);
    if (!onFile) {
        char buf[4096];
        for (;;) {
            const ssize_t n = ::read(ends[0], buf, sizeof buf);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            observed.append(buf, static_cast<std::size_t>(n));
        }
        ::close(ends[0]);
    }
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) why = "the case's process did not end cleanly";
    if (onFile) {
        std::ifstream f(path, std::ios::binary);
        std::stringstream ss;
        ss << f.rdbuf();
        observed = ss.str();
        ::unlink(path.c_str());
    }
    return observed;
}

void sharedStderr(const Rows& rows, const std::string& scratch) {
    for (const std::string& name : caseOrder(rows)) {
        std::vector<std::vector<std::string>> ops;
        std::string want;
        for (const auto& [n, f] : rows) {
            if (n != name) continue;
            if (f.at(0) == "expect") want = f.size() > 1 ? f[1] : std::string();
            else ops.push_back(f);
        }
        for (const bool onFile : {false, true}) {
            if (onFile && !row51::kGathersOnFile) continue;
            std::string why;
            const std::string got = row51::kPresent ? runCase(ops, onFile, scratch, why) : std::string();
            if (why.empty() && got != want) why = "want " + show(want) + ", got " + show(got);
            verdict(onFile ? "shared_stderr.file" : "shared_stderr.pipe", name, why);
        }
    }
}

} // namespace

int main(int argc, char** argv) {
#ifdef ROW51_BIND_V1
    v1p::card("v1_parity_row51_v1");
#else
    v1p::card("v1_parity_row51_v2");
    // Whole-line log gathering is not ported on v2 (row 2.12).
    v1p::expected_fail({
        {"whole_lines/fragment-held-until-end", "whole-line log gathering is not ported on v2"},
        {"whole_lines/batch-keeps-last-fragment", "whole-line log gathering is not ported on v2"},
        {"whole_lines/rest-gives-tail-once", "whole-line log gathering is not ported on v2"},
        {"whole_lines/under-max-held-is-held", "whole-line log gathering is not ported on v2"},
        {"whole_lines/max-held-spills-as-is", "whole-line log gathering is not ported on v2"},
        {"append_lines/batch-one-request-per-line", "whole-line log gathering is not ported on v2"},
        {"append_lines/refusal-stops-at-first", "whole-line log gathering is not ported on v2"},
        {"append_lines/empty-input-no-request", "whole-line log gathering is not ported on v2"},
        {"append_lines/single-line", "whole-line log gathering is not ported on v2"},
        {"shared_stderr.pipe/driver-mid-retirement-notice", "whole-line log gathering is not ported on v2"},
        {"shared_stderr.pipe/stdout-on-same-pipe-gathered-too", "whole-line log gathering is not ported on v2"},
        {"shared_stderr.pipe/rollback-drains-going-back-tail", "whole-line log gathering is not ported on v2"},
        {"shared_stderr.pipe/failed-exec-keeps-stream-in-service", "whole-line log gathering is not ported on v2"},
        {"shared_stderr.pipe/batch-of-lines-then-driver", "whole-line log gathering is not ported on v2"},
        {"shared_stderr.file/driver-mid-retirement-notice", "whole-line log gathering is not ported on v2"},
        {"shared_stderr.file/stdout-on-same-pipe-gathered-too", "whole-line log gathering is not ported on v2"},
        {"shared_stderr.file/rollback-drains-going-back-tail", "whole-line log gathering is not ported on v2"},
        {"shared_stderr.file/failed-exec-keeps-stream-in-service", "whole-line log gathering is not ported on v2"},
        {"shared_stderr.file/batch-of-lines-then-driver", "whole-line log gathering is not ported on v2"},
    });
#endif
    SETUP(argc >= 2, "usage: row51_test <fixture dir> [scratch dir]");
    const std::string dir = argv[1];
    const std::string scratch = argc > 2 ? argv[2] : (std::getenv("TMPDIR") ? std::getenv("TMPDIR") : "/tmp");
    Rows whole, append, shared;
    SETUP(readRows(dir + "/whole_lines.tsv", whole) && readRows(dir + "/append_lines.tsv", append) &&
              readRows(dir + "/shared_stderr.tsv", shared),
          "row51: cannot read the fixture in " + dir);
    std::printf("row51 binding: %s\n", row51::kBinding);
    wholeLines(whole);
    appendLines(append);
    sharedStderr(shared, scratch);
    return v1p::finish();
}

#endif
