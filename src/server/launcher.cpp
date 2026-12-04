// See launcher.h and docs/launcher.md. Each step is policy/nexus_policy.py's (and policy/ai_identity.py's and
// policy/nova_steer.py's) in the same order, saying the same words: the reference is named beside each part, and the
// shared corpus (tests/launcher/corpus.json) holds both to every byte a driver, the server or the person sees.
#include "server/launcher.h"

#include <dirent.h>
#include <fcntl.h>
#include <langinfo.h>
#if defined(__APPLE__)
#include <libproc.h>
#endif
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <clocale>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <random>
#include <regex>
#include <string>
#include <vector>

#include "server/launcher_text.h"
#include "server/sha256.h"

extern "C" {
// policy/native/src/driver_start.rs: policy.star's answer to driver_start, described; or null and why.
char* nexus_star_driver_start_v1(const char* source, const char* context, const char* config, char** err);
void nexus_star_free_v1(char*);
// policy/native/src/driver_start.rs: whether a home file's path part takes only word characters, `.` and `-`.
int nexus_star_home_part_v1(const char* part);
}

extern char** environ;

namespace nexus::server {
namespace {

using launcher::Json;
using launcher::repr;

constexpr size_t kMaxSource = 64 * 1024;
constexpr size_t kMaxContext = 256 * 1024;
const std::vector<std::string> kEfforts = {"low", "medium", "high", "xhigh", "max"};
const std::string kNotice = "nexus_policy: old name read for one release, rename it: ";
const std::string kPrimaryContext =
    "You are chatting with the user in nexus. Help with the requests they make in this conversation.";
const std::string kPrefix = "nexus driver policy: ";
// The project's AGENTS.md on every AI's startup context (nexus_policy.py project_agents), between these two lines.
const std::string kProjectAgentsBegin = "<<< nexus: the project's AGENTS.md >>>";
const std::string kProjectAgentsEnd = "<<< nexus: end of the project's AGENTS.md >>>";
constexpr size_t kMaxProjectAgents = 128 * 1024;
constexpr size_t kMaxStartupContext = 256 * 1024;
constexpr size_t kStartupMargin = 8 * 1024;

// ---------------------------------------------------------------------------------------------------------------
// What went wrong, as the reference's exception would say it (str(error)) and the fields a check reports.

struct Failure {
    enum class Kind { Value, OS, Home } kind = Kind::Value;
    std::string text;
    int err = 0;               // OS, Home: the errno
    bool hasFilename = false;  // OS: an error about a path, which a check names when it is absolute
    std::string filename;
    std::string homePath;  // Home
};
using Problem = std::optional<Failure>;

#define TRY(expr)                              \
    do {                                       \
        if (::nexus::server::Problem p_ = (expr)) \
            return p_;                         \
    } while (0)

// The corpus's faults (tests/launcher/corpus.json, "fault"): a branch no input reaches on its own (a timeout, a full
// disk, a race), taken on purpose in a test build of this file (tests/server launcher_faults, NEXUS_LAUNCHER_FAULTS),
// where NEXUS_LAUNCHER_FAULT names the one; tests/launcher/faults.py takes the same in the reference. A real build has
// none: this is false. The name is read once, at the launcher's start (launchMain), and taken out of the environment,
// so the driver's environment is the reference's and the evaluator, which starts with none, has it too.
bool fault(const char* name) {
#if defined(NEXUS_LAUNCHER_FAULTS)
    static const std::string named = [] {
        const char* f = std::getenv("NEXUS_LAUNCHER_FAULT");
        std::string text = f != nullptr ? f : "";
        ::unsetenv("NEXUS_LAUNCHER_FAULT");
        return text;
    }();
    return !named.empty() && named == name;
#else
    (void)name;
    return false;
#endif
}

Failure valueError(std::string text) {
    Failure f;
    f.text = std::move(text);
    return f;
}

// OSError(errno, strerror, filename[, filename2]): "[Errno N] <strerror>: 'filename'".
Failure osError(int err, const std::string* filename = nullptr, const std::string* filename2 = nullptr) {
    Failure f;
    f.kind = Failure::Kind::OS;
    f.err = err;
    f.text = "[Errno " + std::to_string(err) + "] " + std::strerror(err);
    if (filename != nullptr) {
        f.hasFilename = true;
        f.filename = *filename;
        f.text += ": " + repr(*filename);
        if (filename2 != nullptr) f.text += " -> " + repr(*filename2);
    }
    return f;
}

Failure osErrorAt(int err, const std::string& filename) { return osError(err, &filename); }

// errno.errorcode: the symbolic name of an error number.
const char* errorName(int err) {
    struct Name {
        int number;
        const char* name;
    };
    // Where two names share a number, Python's errno module keeps the one it lists last; these are its choices.
    static const Name names[] = {
        {EPERM, "EPERM"}, {ENOENT, "ENOENT"}, {ESRCH, "ESRCH"}, {EINTR, "EINTR"}, {EIO, "EIO"}, {ENXIO, "ENXIO"},
        {E2BIG, "E2BIG"}, {ENOEXEC, "ENOEXEC"}, {EBADF, "EBADF"}, {ECHILD, "ECHILD"}, {EWOULDBLOCK, "EWOULDBLOCK"},
        {EAGAIN, "EAGAIN"}, {ENOMEM, "ENOMEM"}, {EACCES, "EACCES"}, {EFAULT, "EFAULT"}, {EBUSY, "EBUSY"},
        {EEXIST, "EEXIST"}, {EXDEV, "EXDEV"}, {ENODEV, "ENODEV"}, {ENOTDIR, "ENOTDIR"}, {EISDIR, "EISDIR"},
        {EINVAL, "EINVAL"}, {ENFILE, "ENFILE"}, {EMFILE, "EMFILE"}, {ENOTTY, "ENOTTY"}, {ETXTBSY, "ETXTBSY"},
        {EFBIG, "EFBIG"}, {ENOSPC, "ENOSPC"}, {ESPIPE, "ESPIPE"}, {EROFS, "EROFS"}, {EMLINK, "EMLINK"},
        {EPIPE, "EPIPE"}, {EDOM, "EDOM"}, {ERANGE, "ERANGE"}, {EDEADLK, "EDEADLK"}, {ENAMETOOLONG, "ENAMETOOLONG"},
        {ENOLCK, "ENOLCK"}, {ENOSYS, "ENOSYS"}, {ENOTEMPTY, "ENOTEMPTY"}, {ELOOP, "ELOOP"}, {EOVERFLOW, "EOVERFLOW"},
        {EOPNOTSUPP, "EOPNOTSUPP"}, {ENOTSUP, "ENOTSUP"}, {EDQUOT, "EDQUOT"}, {ESTALE, "ESTALE"},
        {ETIMEDOUT, "ETIMEDOUT"}, {ECONNREFUSED, "ECONNREFUSED"}, {EILSEQ, "EILSEQ"},
#if defined(__APPLE__)
        {EAUTH, "EAUTH"}, {EBADARCH, "EBADARCH"}, {EBADEXEC, "EBADEXEC"}, {EBADMACHO, "EBADMACHO"},
        {ENOATTR, "ENOATTR"},
#endif
    };
    const char* found = nullptr;
    for (const Name& n : names)
        if (n.number == err) found = n.name;
    return found;
}

// ---------------------------------------------------------------------------------------------------------------
// Output.

void writeAll(int fd, const std::string& text) {
    size_t done = 0;
    while (done < text.size()) {
        const ssize_t n = ::write(fd, text.data() + done, text.size() - done);
        if (n < 0) {
            if (errno == EINTR) continue;
            return;
        }
        done += static_cast<size_t>(n);
    }
}

void printLine(int fd, const std::string& text) { writeAll(fd, text + "\n"); }

// ---------------------------------------------------------------------------------------------------------------
// The environment, read and changed as os.environ is.

std::optional<std::string> env(const char* name) {
    const char* v = std::getenv(name);
    if (v == nullptr) return std::nullopt;
    return std::string(v);
}

bool hasNul(const std::string& s) { return s.find('\0') != std::string::npos; }

// ---------------------------------------------------------------------------------------------------------------
// The interpreter's own start (CPython's, which the reference runs under): SIGPIPE and SIGXFSZ ignored, and the C
// locale coerced to UTF-8 in LC_CTYPE (PEP 538). Both reach the driver, as they did through Python.

void startAsPythonDoes() {
    ::signal(SIGPIPE, SIG_IGN);
    ::signal(SIGXFSZ, SIG_IGN);
    const char* all = std::getenv("LC_ALL");
    if (all != nullptr && *all != 0) return;
    const char* ctype = std::setlocale(LC_CTYPE, "");
    if (ctype == nullptr || (std::strcmp(ctype, "C") != 0 && std::strcmp(ctype, "POSIX") != 0)) return;
    for (const char* target : {"C.UTF-8", "C.utf8", "UTF-8"}) {
        if (std::setlocale(LC_CTYPE, target) != nullptr) {
            const char* codeset = nl_langinfo(CODESET);
            if (codeset != nullptr && *codeset != 0) {
                ::setenv("LC_CTYPE", target, 1);
                break;
            }
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------
// The command line, as the reference's argparse takes it: the same lines start a driver, and the same lines are
// refused (exit 2, its usage on standard error, in this program's own words).

struct Option {
    std::string name;  // --account
    bool value;        // takes a value (else a flag)
};

struct Parser {
    std::vector<std::string> positionals;
    bool remainder = false;  // the last positional takes everything after
    std::vector<Option> options;
    std::vector<std::string> choices;  // the first positional's, when it has them
};

struct Args {
    std::string command;
    std::vector<std::string> positional;
    std::vector<std::string> arguments;  // the remainder
    std::vector<std::pair<std::string, std::string>> values;
    std::vector<std::string> flags;

    std::string value(const std::string& name, const std::string& fallback) const {
        std::string out = fallback;
        for (const auto& [k, v] : values)
            if (k == name) out = v;
        return out;
    }
    bool flag(const std::string& name) const {
        for (const std::string& f : flags)
            if (f == name) return true;
        return false;
    }
};

const char* const kUsage =
    "usage: nexus server launch {check,driver,bus-grants,bus-roster,identity,ai-driver,friend-driver,primary-driver} "
    "...\n";

int usageError(const std::string& why) {
    writeAll(STDERR_FILENO, std::string(kUsage) + "nexus server launch: error: " + why + "\n");
    return 2;
}

int help() {
    writeAll(STDOUT_FILENO,
             std::string(kUsage) +
                 "\nnexus's server-side driver_start policy hook: the AI launcher (docs/launcher.md).\n"
                 "  primary-driver <harness> <program> [<argument>...]\n"
                 "  ai-driver <profile> <ai> <harness> <program> [<argument>...]\n"
                 "  driver <profile> <ai> <node> <entry> [<argument>...]\n"
                 "  check <profile> <ai> [--account NAME] [--resuming]\n"
                 "  identity <profile> <ai> [--harness H]\n"
                 "  bus-roster <profile> [--startup-policy]\n"
                 "  bus-grants <profile>\n");
    return 0;
}

const Parser* parserFor(const std::string& command) {
    static const Parser check{{"profile", "ai"}, false, {{"--account", true}, {"--resuming", false}}, {}};
    static const Parser driver{{"profile", "ai", "node", "entry"}, true, {}, {}};
    static const Parser busGrants{{"profile"}, false, {}, {}};
    static const Parser busRoster{{"profile"}, false, {{"--startup-policy", false}}, {}};
    static const Parser identity{{"profile", "ai"}, false, {{"--harness", true}}, {}};
    static const Parser ai{{"profile", "ai", "harness", "program"}, true, {}, {}};
    static const Parser primary{
        {"harness", "program"}, true, {}, {"claude", "codex", "antigravity", "grok", "muse"}};
    if (command == "check") return &check;
    if (command == "driver") return &driver;
    if (command == "bus-grants") return &busGrants;
    if (command == "bus-roster") return &busRoster;
    if (command == "identity") return &identity;
    if (command == "ai-driver" || command == "friend-driver") return &ai;
    if (command == "primary-driver") return &primary;
    return nullptr;
}

// argparse's reading of one argument: 'A' an argument, 'O' an option (known or not), '-' the first "--". Sets
// `option` to the option it names (or empty when it names none) and `inline` to a value after '='.
char classify(const std::string& s, const Parser& p, std::string& option, std::optional<std::string>& inlineValue,
              bool& ambiguous) {
    option.clear();
    inlineValue.reset();
    ambiguous = false;
    if (s.empty() || s[0] != '-') return 'A';
    std::vector<std::string> names{"-h", "--help"};
    for (const Option& o : p.options) names.push_back(o.name);
    for (const std::string& n : names) {
        if (s == n) {
            option = n;
            return 'O';
        }
    }
    if (s.size() == 1) return 'A';
    const size_t eq = s.find('=');
    if (eq != std::string::npos) {
        const std::string head = s.substr(0, eq);
        for (const std::string& n : names) {
            if (head == n) {
                option = n;
                inlineValue = s.substr(eq + 1);
                return 'O';
            }
        }
    }
    if (s.rfind("--", 0) == 0) {
        const std::string head = eq == std::string::npos ? s : s.substr(0, eq);
        std::vector<std::string> matches;
        for (const std::string& n : names)
            if (n.rfind("--", 0) == 0 && n.rfind(head, 0) == 0) matches.push_back(n);
        if (matches.size() > 1) {
            ambiguous = true;
            return 'O';
        }
        if (matches.size() == 1) {
            option = matches[0];
            if (eq != std::string::npos) inlineValue = s.substr(eq + 1);
            return 'O';
        }
    }
    static const std::regex negative("^-[0-9]+$|^-[0-9]*\\.[0-9]+$");
    if (std::regex_match(s, negative)) return 'A';
    if (s.find(' ') != std::string::npos) return 'A';
    return 'O';
}

bool takesValue(const Parser& p, const std::string& option) {
    for (const Option& o : p.options)
        if (o.name == option) return o.value;
    return false;
}

// argparse's _parse_known_args over one command's arguments. Returns -1 when parsed, else the exit status.
int parseCommand(const Parser& p, const std::vector<std::string>& in, Args& args) {
    std::string pattern;
    std::vector<std::string> option(in.size());
    std::vector<std::optional<std::string>> inlineValue(in.size());
    bool afterDashes = false;
    for (size_t i = 0; i < in.size(); ++i) {
        if (afterDashes) {
            pattern += 'A';
            continue;
        }
        if (in[i] == "--") {
            pattern += '-';
            afterDashes = true;
            continue;
        }
        bool ambiguous = false;
        pattern += classify(in[i], p, option[i], inlineValue[i], ambiguous);
        if (ambiguous) return usageError("ambiguous option: " + in[i]);
    }
    std::vector<std::string> extras;
    size_t nextPositional = 0;  // positionals not yet taken start here (the remainder counts as one more)
    const size_t total = p.positionals.size() + (p.remainder ? 1 : 0);
    auto consumePositionals = [&](size_t start) -> size_t {
        const std::string rest = pattern.substr(start);
        for (size_t count = total - nextPositional; count > 0; --count) {
            std::string re;
            for (size_t k = nextPositional; k < nextPositional + count; ++k)
                re += (p.remainder && k == p.positionals.size()) ? "([-AO]*)" : "(-*A-*)";
            std::smatch m;
            if (!std::regex_search(rest, m, std::regex(re), std::regex_constants::match_continuous)) continue;
            size_t at = start;
            for (size_t g = 1; g < m.size(); ++g) {
                const size_t len = static_cast<size_t>(m.length(static_cast<int>(g)));
                std::vector<std::string> taken(in.begin() + static_cast<long>(at),
                                               in.begin() + static_cast<long>(at + len));
                const size_t which = nextPositional + g - 1;
                if (p.remainder && which == p.positionals.size()) {
                    args.arguments = taken;
                } else {
                    // A positional's "--" around it is dropped (argparse removes the first one).
                    for (auto it = taken.begin(); it != taken.end(); ++it) {
                        if (*it == "--") {
                            taken.erase(it);
                            break;
                        }
                    }
                    const std::string v = taken.empty() ? std::string() : taken[0];
                    if (which == 0 && !p.choices.empty()) {
                        bool ok = false;
                        for (const std::string& c : p.choices) ok = ok || c == v;
                        if (!ok) return static_cast<size_t>(-1);
                    }
                    args.positional.push_back(v);
                }
                at += len;
            }
            nextPositional += count;
            return at;
        }
        return start;
    };
    std::vector<size_t> optionAt;
    for (size_t i = 0; i < pattern.size(); ++i)
        if (pattern[i] == 'O') optionAt.push_back(i);
    size_t start = 0;
    const long maxOption = optionAt.empty() ? -1 : static_cast<long>(optionAt.back());
    while (static_cast<long>(start) <= maxOption) {
        size_t next = 0;
        for (size_t i : optionAt) {
            if (i >= start) {
                next = i;
                break;
            }
        }
        if (start != next) {
            const size_t end = consumePositionals(start);
            if (end == static_cast<size_t>(-1)) return usageError("argument harness: invalid choice");
            if (end > start) {
                start = end;
                continue;
            }
        }
        if (pattern[start] != 'O') {
            for (size_t k = start; k < next; ++k) extras.push_back(in[k]);
            start = next;
        }
        // consume_optional
        const std::string& name = option[start];
        if (name.empty()) {
            extras.push_back(in[start]);
            start += 1;
            continue;
        }
        if (name == "-h" || name == "--help") return help();
        if (inlineValue[start]) {
            if (!takesValue(p, name)) return usageError("argument " + name + ": ignored explicit argument");
            args.values.emplace_back(name, *inlineValue[start]);
            start += 1;
            continue;
        }
        if (takesValue(p, name)) {
            if (start + 1 >= pattern.size() || pattern[start + 1] != 'A')
                return usageError("argument " + name + ": expected one argument");
            args.values.emplace_back(name, in[start + 1]);
            start += 2;
        } else {
            args.flags.push_back(name);
            start += 1;
        }
    }
    const size_t stop = consumePositionals(start);
    if (stop == static_cast<size_t>(-1)) return usageError("argument harness: invalid choice");
    for (size_t k = stop; k < in.size(); ++k) extras.push_back(in[k]);
    if (nextPositional < total) {
        // A remainder may be empty; every other positional is required.
        if (!(p.remainder && nextPositional == p.positionals.size()))
            return usageError("the following arguments are required");
    }
    if (!extras.empty()) return usageError("unrecognized arguments");
    return -1;
}

// Which build this launcher is, for a refusal: `build <name>` when the program is `.../builds/<name>/bin/<program>`
// (the server's own layout, through its `current` link: the directory resolved, never the program's own name, which
// may be a link to the one program), else the program's path.
std::string thisBuild(const char* program) {
    std::string path = program == nullptr ? std::string() : program;
    const size_t slash = path.rfind('/');
    if (slash != std::string::npos && slash > 0) {
        if (char* real = ::realpath(path.substr(0, slash).c_str(), nullptr)) {
            path = std::string(real) + path.substr(slash);
            std::free(real);
        }
    }
    const size_t bin = path.rfind("/bin/");
    if (bin != std::string::npos && path.find('/', bin + 5) == std::string::npos) {
        const size_t name = path.rfind('/', bin - 1);
        const size_t builds = name == std::string::npos || name == 0 ? std::string::npos : path.rfind('/', name - 1);
        if (builds != std::string::npos && path.compare(builds + 1, name - builds - 1, "builds") == 0)
            return "build " + path.substr(name + 1, bin - name - 1);
    }
    return "the nexus-server at " + path;
}

// A command this launcher does not have: a drivers file line written for another build's launcher (docs/launcher.md,
// "Commands"). The AI on it fails loudly, as a start's failure does: a stand-in hello and one error line naming the line
// and this build, on standard output; then the usage on standard error and exit 2, as for any refused command line.
// The reference says the same in its own words for the build (policy/nexus_policy.py unknown_command).
int unknownCommand(const char* program, const std::vector<std::string>& line) {
    Json hello = Json::object();
    hello.set("kind", Json::string("hello"));
    hello.set("protocol", Json::integer(1));
    hello.set("harness", Json::string("claude"));
    hello.set("features", Json::array({Json::string("limit")}));
    printLine(STDOUT_FILENO, launcher::dumpJson(hello));
    std::string words;
    for (const std::string& w : line) words += (words.empty() ? "" : " ") + w;
    const std::string cause = kPrefix + launcher::prefix(launcher::oneLine(
        thisBuild(program) + " has no launcher command " + repr(line[0]) + ", so the drivers file line that starts `" +
        words + "` cannot start its AI here: it was written for a launcher that has the command"), 500);
    Json error = Json::object();
    error.set("kind", Json::string("error"));
    error.set("code", Json::string("other"));
    error.set("cause", Json::string(cause));
    error.set("fix", Json::string("Point the line at the launcher of the build that wrote it, or change its command to "
                                  "one this launcher has (docs/launcher.md, \"Commands\")."));
    printLine(STDOUT_FILENO, launcher::dumpJson(error));
    return usageError("argument command: invalid choice: " + repr(line[0]));
}

int parse(const char* program, int argc, char** argv, Args& args) {
    std::vector<std::string> in(argv, argv + argc);
    size_t i = 0;
    // The top level takes -h and the command.
    while (i < in.size() && !in[i].empty() && in[i][0] == '-' && in[i] != "-") {
        if (in[i] == "--") {
            ++i;
            break;
        }
        if (in[i] == "-h" || (in[i].size() >= 3 && std::string("--help").rfind(in[i], 0) == 0)) return help();
        return usageError("unrecognized arguments: " + in[i]);
    }
    if (i >= in.size()) return usageError("the following arguments are required: command");
    args.command = in[i];
    const Parser* p = parserFor(args.command);
    if (p == nullptr) return unknownCommand(program, std::vector<std::string>(in.begin() + static_cast<long>(i), in.end()));
    return parseCommand(*p, std::vector<std::string>(in.begin() + static_cast<long>(i) + 1, in.end()), args);
}

// ---------------------------------------------------------------------------------------------------------------
// Profile files (nexus_policy.py read_profile_file, read_json).

struct Fd {
    int fd = -1;
    Fd() = default;
    explicit Fd(int f) : fd(f) {}
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    ~Fd() {
        if (fd >= 0) ::close(fd);
    }
};

// os.open(profile, O_RDONLY | O_DIRECTORY | O_NOFOLLOW).
Problem openProfile(const std::string& profile, Fd& out) {
    if (hasNul(profile)) return valueError("open: embedded null character in path");
    out.fd = ::open(profile.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (out.fd < 0) return osErrorAt(errno, profile);
    return std::nullopt;
}

Problem readProfileFile(int directory, const std::string& name, std::string& text) {
    Fd file(::openat(directory, name.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC));
    if (file.fd < 0) return osErrorAt(errno, name);
    struct stat info{};
    if (::fstat(file.fd, &info) != 0) return osError(errno);
    if (S_ISDIR(info.st_mode)) {
        // os.fdopen's own refusal of a directory names the descriptor.
        Failure f = osError(EISDIR);
        f.text += ": " + std::to_string(file.fd);
        return f;
    }
    if (!S_ISREG(info.st_mode) || info.st_nlink != 1) return valueError(name + " must be a regular file with one link");
    std::string data;
    char buf[16384];
    while (data.size() <= kMaxSource) {
        const ssize_t n = ::read(file.fd, buf, sizeof buf);
        if (n < 0) {
            if (errno == EINTR) continue;
            return osError(errno);
        }
        if (n == 0) break;
        data.append(buf, static_cast<size_t>(n));
    }
    if (data.size() > kMaxSource) return valueError(name + " exceeds " + std::to_string(kMaxSource) + " bytes");
    if (!launcher::validUtf8(data)) return valueError(name + " is not UTF-8 text");
    text = std::move(data);
    return std::nullopt;
}

Problem readJson(const std::string& text, const std::string& name, Json& out) {
    if (!launcher::parseJson(text, out)) return valueError(name + " is not valid JSON");
    return std::nullopt;
}

// ---------------------------------------------------------------------------------------------------------------
// Running a program and reading its output (ai_identity.py output(): subprocess.run(argv, stdin=DEVNULL,
// capture_output=True, timeout=10)).

std::string baseName(const std::string& path) {
    const std::string p = launcher::purePath(path);
    if (p == "." || p == "/" || p == "//") return "";
    const size_t slash = p.rfind('/');
    return slash == std::string::npos ? p : p.substr(slash + 1);
}

// The places subprocess tries for a program: itself when it has a directory, else each directory on the PATH.
std::vector<std::string> executables(const std::string& program) {
    if (program.find('/') != std::string::npos) return {program};
    const std::optional<std::string> path = env("PATH");
    const std::string list = path ? *path : "/bin:/usr/bin";
    std::vector<std::string> out;
    size_t i = 0;
    while (true) {
        const size_t j = list.find(':', i);
        const std::string dir = list.substr(i, j == std::string::npos ? std::string::npos : j - i);
        out.push_back(dir.empty() ? program : (dir.back() == '/' ? dir + program : dir + "/" + program));
        if (j == std::string::npos) break;
        i = j + 1;
    }
    return out;
}

// subprocess's close_fds: every descriptor from `lowest` up but `keep`, in the child after fork (this process runs one
// thread, so listing a directory there is safe). The open ones as the system lists them (/proc/self/fd, /dev/fd), as
// Python's _posixsubprocess finds them; failing that, every number below the descriptor limit, however high.
void closeFrom(int lowest, int keep) {
    for (const char* listing : {"/proc/self/fd", "/dev/fd"}) {
        DIR* d = ::opendir(listing);
        if (d == nullptr) continue;
        const int own = ::dirfd(d);
        std::vector<int> open;
        while (dirent* e = ::readdir(d)) {
            char* end = nullptr;
            const long fd = std::strtol(e->d_name, &end, 10);
            if (end != e->d_name && *end == 0 && fd >= lowest && fd != keep && fd != own) open.push_back(int(fd));
        }
        ::closedir(d);
        for (int fd : open) ::close(fd);
        return;
    }
    rlimit limit{};
    const rlim_t max = ::getrlimit(RLIMIT_NOFILE, &limit) == 0 && limit.rlim_cur != RLIM_INFINITY ? limit.rlim_cur
                                                                                                    : rlim_t(1) << 20;
    for (rlim_t fd = rlim_t(lowest); fd < max; ++fd)
        if (int(fd) != keep) ::close(int(fd));
}

// A pipe's two ends, closed when it goes unless taken.
struct Pipe {
    int fd[2] = {-1, -1};
    Pipe() = default;
    Pipe(const Pipe&) = delete;
    Pipe& operator=(const Pipe&) = delete;
    ~Pipe() {
        for (int f : fd)
            if (f >= 0) ::close(f);
    }
    bool make() { return ::pipe(fd) == 0; }
    void close(int end) {
        if (fd[end] >= 0) ::close(fd[end]);
        fd[end] = -1;
    }
};

Problem runProgram(const std::vector<std::string>& argv, std::string& out, int& status) {
    for (const std::string& a : argv)
        if (hasNul(a)) return valueError("embedded null byte");
    Pipe outPipe, errPipe, execPipe;
    if (!outPipe.make() || !errPipe.make() || !execPipe.make()) return osError(errno);
    ::fcntl(execPipe.fd[1], F_SETFD, FD_CLOEXEC);
    std::vector<std::string> tries = executables(argv[0]);
    std::vector<char*> args;
    for (const std::string& a : argv) args.push_back(const_cast<char*>(a.c_str()));
    args.push_back(nullptr);
    const pid_t pid = ::fork();
    if (pid < 0) return osError(errno);
    if (pid == 0) {
        const int devnull = ::open("/dev/null", O_RDONLY);
        ::dup2(devnull, 0);
        ::dup2(outPipe.fd[1], 1);
        ::dup2(errPipe.fd[1], 2);
        closeFrom(3, execPipe.fd[1]);
        // subprocess's restore_signals: what Python ignores, the program gets back.
        ::signal(SIGPIPE, SIG_DFL);
        ::signal(SIGXFSZ, SIG_DFL);
        int saved = 0;
        for (const std::string& t : tries) {
            ::execve(t.c_str(), args.data(), environ);
            if (errno != ENOENT && errno != ENOTDIR && saved == 0) saved = errno;
        }
        const int e = saved ? saved : errno;
        (void)!::write(execPipe.fd[1], &e, sizeof e);
        ::_exit(255);
    }
    outPipe.close(1);
    errPipe.close(1);
    execPipe.close(1);
    int execErr = 0;
    ssize_t got = 0;
    while ((got = ::read(execPipe.fd[0], &execErr, sizeof execErr)) < 0 && errno == EINTR) {
    }
    execPipe.close(0);
    if (got == static_cast<ssize_t>(sizeof execErr)) {
        int ws = 0;
        while (::waitpid(pid, &ws, 0) < 0 && errno == EINTR) {
        }
        return osErrorAt(execErr, argv[0]);
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    pollfd fds[2] = {{outPipe.fd[0], POLLIN, 0}, {errPipe.fd[0], POLLIN, 0}};
    int open = 2;
    bool timedOut = false;
    char buf[65536];
    while (open > 0) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
        if (left.count() <= 0) {
            timedOut = true;
            break;
        }
        const int r = ::poll(fds, 2, static_cast<int>(left.count()));
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        for (pollfd& p : fds) {
            if (p.fd < 0 || !(p.revents & (POLLIN | POLLHUP | POLLERR))) continue;
            const ssize_t n = ::read(p.fd, buf, sizeof buf);
            if (n > 0) {
                if (&p == &fds[0]) out.append(buf, static_cast<size_t>(n));
            } else if (n == 0 || errno != EINTR) {
                p.fd = -1;
                --open;
            }
        }
    }
    // The fault: the program has answered, and its time is up as it does (what it did, it did: the registry's calls).
    timedOut = timedOut || fault("program-timeout");
    if (timedOut) ::kill(pid, SIGKILL);
    int ws = 0;
    while (::waitpid(pid, &ws, 0) < 0 && errno == EINTR) {
    }
    if (timedOut) return valueError("Command '" + repr(argv) + "' timed out after 10 seconds");
    status = WIFEXITED(ws) ? WEXITSTATUS(ws) : -WTERMSIG(ws);
    return std::nullopt;
}

Problem output(const std::vector<std::string>& argv, std::string& out) {
    int status = 0;
    TRY(runProgram(argv, out, status));
    if (status != 0)
        return valueError(baseName(argv[0]) + " could not read the configured AI definition or home revision");
    return std::nullopt;
}

// ---------------------------------------------------------------------------------------------------------------
// The AI registry and the AI's committed home (ai_identity.py).

bool fullMatch(const std::string& s, const char* pattern) {
    return std::regex_match(s, std::regex(pattern));
}

bool identifier(const std::string& s) { return fullMatch(s, "[a-zA-Z0-9][a-zA-Z0-9._:/-]{0,127}"); }

Problem registryItems(const Json& config, const std::vector<std::string>& arguments, std::vector<Json>& items) {
    if (!config.isObject()) return valueError("identities.json must be an object");
    std::vector<std::string> command{"nova-config"};
    if (const Json* given = config.get("nova_config")) {
        bool ok = given->isArray() && !given->items.empty();
        for (const Json& v : given->items) ok = ok && v.isString() && !v.text.empty();
        if (!ok) return valueError("nova_config must be a program and its arguments");
        command.clear();
        for (const Json& v : given->items) command.push_back(v.text);
    }
    // nova-config names its registry rows "friend"; the word stays only at this boundary.
    std::vector<std::string> argv{command[0], "friend"};
    argv.insert(argv.end(), arguments.begin(), arguments.end());
    argv.push_back("--json");
    argv.insert(argv.end(), command.begin() + 1, command.end());
    std::string answer;
    TRY(output(argv, answer));
    Json response;
    if (!launcher::parseJsonBytes(answer, response)) return valueError("nova-config could not read the AI registry");
    const Json* result = response.get("result");
    const Json* status = result != nullptr ? result->get("status") : nullptr;
    const Json* list = response.get("items");
    if (!response.isObject() || result == nullptr || !result->isObject() || status == nullptr ||
        !(*status == Json::string("ok")) || list == nullptr || !list->isArray())
        return valueError("nova-config could not read the AI registry");
    items = list->items;
    return std::nullopt;
}

bool listenerShape(const std::string& a) {
    if (!fullMatch(a, "127[.]0[.]0[.]1:[1-9][0-9]{0,4}")) return false;
    return std::atol(a.substr(a.rfind(':') + 1).c_str()) <= 65535;
}

Problem busEndpoint(const Json* address, std::string& out) {
    out.clear();
    if (address == nullptr || (address->isString() && address->text.empty())) return std::nullopt;
    if (!address->isString() || !listenerShape(address->text))
        return valueError("startup.bus_listener must be 127.0.0.1:<port> with port 1 through 65535");
    out = address->text;
    return std::nullopt;
}

Problem nativeBusEndpoint(const Json& startup, std::string& out) {
    TRY(busEndpoint(startup.get("bus_listener"), out));
    if (out.empty()) return valueError("startup.bus_owner requires startup.bus_listener for that AI");
    return std::nullopt;
}

Problem busOwner(const Json& startup, std::string& out) {
    const Json* owner = startup.get("bus_owner");
    out.clear();
    if (owner == nullptr) return std::nullopt;
    if (!(*owner == Json::string("")) && !(*owner == Json::string("nexus-server")))
        return valueError("startup.bus_owner must be nexus-server or omitted");
    out = owner->text;
    if (!out.empty()) {
        std::string address;
        TRY(nativeBusEndpoint(startup, address));
    }
    return std::nullopt;
}

struct RosterRow {
    std::vector<std::string> fields;
};

Problem busRoster(const Json& config, bool includePolicy, std::vector<RosterRow>& roster) {
    std::vector<Json> items;
    TRY(registryItems(config, {"list"}, items));
    std::vector<std::string> names;
    for (const Json& item : items) {
        const Json* kind = item.get("kind");
        if (!item.isObject() || kind == nullptr || !kind->isString())
            return valueError("nova-config returned an invalid AI registry item");
        // nova-config's row kind is "friend"; the word stays only at this boundary.
        if (kind->text != "friend") continue;
        const Json* row = item.get("fields");
        const Json* enabled = row != nullptr ? row->get("enabled") : nullptr;
        if (row == nullptr || !row->isObject() || enabled == nullptr || !enabled->isBool())
            return valueError("nova-config returned invalid AI registry fields");
        if (!enabled->boolean) continue;
        const Json* name = row->get("name");
        const Json* harness = row->get("harness");
        if (name == nullptr || !name->isString() || !fullMatch(name->text, "[A-Za-z0-9][A-Za-z0-9._-]{0,127}") ||
            harness == nullptr || !harness->isString() || !identifier(harness->text))
            return valueError("invalid AI name or harness in the message bus roster");
        for (const std::string& n : names)
            if (n == name->text) return valueError("nova-config returned duplicate enabled rows for one AI");
        names.push_back(name->text);
        Json startup = Json::object();
        if (const Json* s = row->get("startup"); s != nullptr && s->kind != Json::Kind::Null) {
            if (!s->isObject()) return valueError("the AI registry startup field must be an object");
            startup = *s;
        }
        std::string address;
        const Json* owner = startup.get("bus_owner");
        if (owner != nullptr && *owner == Json::string("nexus-server")) TRY(nativeBusEndpoint(startup, address));
        RosterRow r{{name->text, harness->text, address}};
        if (includePolicy) {
            const Json* mode = startup.get("no_sandbox");
            if (mode != nullptr && !mode->isBool()) return valueError("invalid no_sandbox registry setting");
            r.fields.push_back(mode != nullptr && mode->boolean ? "no-sandbox" : "sandbox");
        }
        roster.push_back(std::move(r));
    }
    return std::nullopt;
}

// HomeUnreadable: the AI's home cannot be listed, said in words, with its path and errno.
Failure homeUnreadable(const std::string& home, int err, const std::string& words) {
    Failure f;
    f.kind = Failure::Kind::Home;
    f.err = err;
    f.homePath = home;
    f.text = words + " (" + std::strerror(err) + ")";
    return f;
}

Problem readableHome(const std::string& name, const std::string& home) {
    if (hasNul(home)) return valueError("listdir: embedded null character in path");
    DIR* d = fault("home-eperm") ? (errno = EPERM, nullptr) : ::opendir(home.c_str());
    if (d != nullptr) {
        ::closedir(d);
        return std::nullopt;
    }
    const int err = errno;
    if (err == EPERM || err == EACCES) {
#if defined(__APPLE__)
        if (err == EPERM)
            return homeUnreadable(home, err,
                                  name + "'s home folder (" + home +
                                      ") can't be read: macOS hasn't given nexus-server access to that drive or "
                                      "folder. Grant Full Disk Access to nexus-server in System Settings, Privacy & "
                                      "Security, or move " +
                                      name + "'s home to a folder nexus-server can read.");
#endif
        return homeUnreadable(home, err,
                              name + "'s home folder (" + home +
                                  ") can't be read: its permissions keep out the user nexus-server runs as. Give that "
                                  "user read access to it, or move " +
                                  name + "'s home to a folder that user can read.");
    }
    if (err == ENOENT)
        return homeUnreadable(home, err,
                              name + "'s home folder (" + home + ") does not exist. Check the drive it is on is "
                                  "mounted, or correct " + name + "'s home in nova-config.");
    if (err == ENOTDIR)
        return homeUnreadable(home, err,
                              name + "'s home (" + home + ") is not a folder. Correct " + name +
                                  "'s home in nova-config.");
    return homeUnreadable(home, err, name + "'s home folder (" + home + ") can't be read");
}

std::string realPath(const std::string& p) {
    char* r = ::realpath(p.c_str(), nullptr);
    if (r == nullptr) return launcher::normpath(p);
    std::string out(r);
    std::free(r);
    return out;
}

struct Identity {
    std::string prompt;
    Json data;  // the reference's identity dict, in its order
    std::string text(const char* key) const {
        const Json* v = data.get(key);
        return v != nullptr && v->isString() ? v->text : std::string();
    }
    std::vector<std::string> list(const char* key) const {
        std::vector<std::string> out;
        if (const Json* v = data.get(key))
            for (const Json& item : v->items) out.push_back(item.text);
        return out;
    }
};

Problem directories(const std::string& name, const Json& spec, const char* key, Json& out) {
    const Json* roots = spec.get(key);
    out = roots != nullptr ? *roots : Json::array({});
    bool ok = out.isArray();
    for (const Json& d : out.items) {
        ok = ok && d.isString() && !d.text.empty() && d.text[0] == '/' && launcher::normpath(d.text) == d.text &&
             d.text != "/" && d.text.find_first_of(std::string("\0\r\n*?[]", 8)) == std::string::npos;
    }
    if (!ok) return valueError(name + ": " + key + " must be a list of absolute directories");
    return std::nullopt;
}

Problem resolve(const Json& config, const std::string& name, const std::string* harness, Identity& id) {
    if (!fullMatch(name, "[A-Za-z0-9][A-Za-z0-9._-]{0,63}")) return valueError("invalid AI name");
    std::vector<Json> items;
    TRY(registryItems(config, {"show", name}, items));
    // nova-config's row kind is "friend"; the word stays only at this boundary.
    if (items.size() != 1 || !items[0].isObject() || items[0].get("kind") == nullptr ||
        !(*items[0].get("kind") == Json::string("friend")))
        return valueError("nova-config returned no unique definition for " + name);
    const Json* rowp = items[0].get("fields");
    if (rowp == nullptr || !rowp->isObject()) return valueError("nova-config returned invalid AI registry fields");
    const Json& row = *rowp;
    const Json* rowName = row.get("name");
    const Json* enabled = row.get("enabled");
    if (rowName == nullptr || !(*rowName == Json::string(name)) || enabled == nullptr || !enabled->isBool() ||
        !enabled->boolean)
        return valueError(name + " is missing or disabled in nova-config");
    const Json* route = row.get("harness");
    const Json model = row.get("model") != nullptr ? *row.get("model") : Json::string("");
    if (route == nullptr || !route->isString() || !identifier(route->text) || !model.isString() ||
        (!model.text.empty() && !identifier(model.text)))
        return valueError("invalid harness or model in the nova-config definition for " + name);
    if (harness != nullptr && *harness != route->text)
        return valueError(name + " uses the " + route->text + " harness in nova-config; the configured driver is " +
                          *harness);
    const Json* specp = row.get("startup");
    if (specp == nullptr || !specp->isObject() || specp->items.empty())
        return valueError("no startup definition for " + name + " in nova-config");
    const Json& spec = *specp;
    const Json noSandbox = spec.get("no_sandbox") != nullptr ? *spec.get("no_sandbox") : Json::flag(false);
    if (!noSandbox.isBool()) return valueError("no_sandbox must be boolean");
    const Json* home = spec.get("home");
    const Json* files = spec.get("files");
    const Json* prefix = spec.get("prefix");
    if (home == nullptr || !home->isString() || home->text.empty() || home->text[0] != '/' || prefix == nullptr ||
        !prefix->isString() || launcher::strip(prefix->text).empty())
        return valueError(name + " needs an absolute home checkout and startup prefix");
    if (files == nullptr || !files->isArray() || files->items.empty() || files->items.size() > 32)
        return valueError(name + " needs an ordered list of home files");
    TRY(readableHome(name, home->text));
    const std::vector<std::string> git{"git", "-C", home->text};
    auto gitArgs = [&](std::initializer_list<std::string> rest) {
        std::vector<std::string> a = git;
        a.insert(a.end(), rest.begin(), rest.end());
        return a;
    };
    std::string top;
    TRY(output(gitArgs({"rev-parse", "--show-toplevel"}), top));
    if (!launcher::validUtf8(top)) return valueError("'utf-8' codec can't decode the checkout's path");
    if (realPath(launcher::strip(top)) != realPath(home->text))
        return valueError(name + "'s home must be the root of its checkout");
    std::string revision;
    TRY(output(gitArgs({"rev-parse", "--verify", "HEAD^{commit}"}), revision));
    revision = launcher::strip(revision);
    Json definition = Json::object();
    for (const char* k : {"name", "harness", "model", "pronouns", "note"})
        if (const Json* v = row.get(k)) definition.set(k, *v);
    // Names nova-config's own record ("nova-config friend"), so the word stays at this boundary.
    // One path for one home (docs/one-home.md): the checkout by its real path, and the configured spelling beside it
    // only when a link makes it another name for the same folder (ai_identity.resolve).
    std::string configured = home->text;
    while (configured.size() > 1 && configured.back() == '/') configured.pop_back();
    const std::string real = realPath(home->text);
    const std::string named = "Home checkout: " + real +
                              (real == configured ? "" : " (the same folder as " + home->text + ", a link to it)");
    std::vector<std::string> pieces{prefix->text, named,
                                    "nova-config friend: " + launcher::dumpJson(definition, false)};
    for (const Json& file : files->items) {
        bool ok = file.isString();
        if (ok) {
            size_t i = 0;
            const std::string& f = file.text;
            while (ok) {
                size_t j = f.find('/', i);
                if (j == std::string::npos) j = f.size();
                const std::string part = f.substr(i, j - i);
                // The reference's `[\w.-]+` on a str: Unicode word characters (docs/launcher.md).
                ok = !hasNul(part) && nexus_star_home_part_v1(part.c_str()) == 1 && part != "." && part != "..";
                if (j == f.size()) break;
                i = j + 1;
            }
        }
        if (!ok) return valueError("home files must be relative paths inside the checkout");
        const std::string& filename = file.text;
        std::string entry;
        TRY(output(gitArgs({"ls-tree", "-z", revision, "--", filename}), entry));
        if (entry.rfind("100644 blob ", 0) != 0 && entry.rfind("100755 blob ", 0) != 0)
            return valueError(name + ": " + filename + " is not a committed regular file");
        const std::string blob = revision + ":" + filename;
        std::string size;
        TRY(output(gitArgs({"cat-file", "-s", blob}), size));
        if (std::strtoull(launcher::strip(size).c_str(), nullptr, 10) > kMaxContext)
            return valueError(filename + " exceeds the startup context limit");
        std::string contents;
        TRY(output(gitArgs({"cat-file", "blob", blob}), contents));
        if (!launcher::validUtf8(contents) || launcher::strip(contents).empty() ||
            contents.find('\0') != std::string::npos)
            return valueError(name + ": " + filename + " must contain UTF-8 text");
        pieces.push_back("# " + filename + "\n\n" + contents);
        size_t total = 0;
        for (const std::string& p : pieces) total += p.size() + 2;
        if (total > kMaxContext)
            return valueError(name + "'s startup context exceeds " + std::to_string(kMaxContext) + " bytes");
    }
    Json writable, readable;
    TRY(directories(name, spec, "writable_dirs", writable));
    TRY(directories(name, spec, "readable_dirs", readable));
    std::string listener, owner;
    TRY(busEndpoint(spec.get("bus_listener"), listener));
    TRY(busOwner(spec, owner));
    std::string prompt;
    for (size_t i = 0; i < pieces.size(); ++i) {
        if (i) prompt += "\n\n";
        prompt += pieces[i];
    }
    Json d = Json::object();
    d.set("no_sandbox", noSandbox);
    d.set("ai", Json::string(name));
    d.set("harness", *route);
    d.set("model", model);
    d.set("home", *home);
    d.set("repository", spec.get("repository") != nullptr ? *spec.get("repository") : Json::string(""));
    d.set("pronouns", row.get("pronouns") != nullptr ? *row.get("pronouns") : Json::string(""));
    d.set("writable_dirs", writable);
    d.set("readable_dirs", readable);
    d.set("bus_listener", Json::string(listener));
    d.set("bus_owner", Json::string(owner));
    d.set("github_ssh_alias",
          spec.get("github_ssh_alias") != nullptr ? *spec.get("github_ssh_alias") : Json::string(""));
    d.set("revision", Json::string(revision));
    d.set("files", *files);
    d.set("sha256", Json::string(sha256Hex(prompt)));
    id.prompt = std::move(prompt);
    id.data = std::move(d);
    return std::nullopt;
}

// ---------------------------------------------------------------------------------------------------------------
// The nova-* stand-ins (nova_steer.py): the one table, in the reference's order. The corpus holds this table and
// nova_steer.STEER to the same digest, scripts and instructions.

struct Steer {
    const char* command;
    const char* verb;
    const char* tool;
};

const Steer kSteer[] = {
    {"nova-bus", "send", "nexus_bus_send"},
    {"nova-bus", "who", "nexus_bus_status"},
    {"nova-bus", "pending", "nexus_bus_status"},
    {"nova-bus", "show", "nexus_bus_status"},
    {"nova-cairn", "", "nexus_cairn"},
    {"nova-roadmap", "", "nexus_roadmap"},
    {"nova-reserve", "set", "nexus_reserve"},
    {"nova-secrets", "exec", "nexus_secrets"},
    {"nova-config", "", "nexus_registry"},
    {"nova-sprint", "", "nexus_sprint"},
    {"nova-fleet", "", "nexus_fleet"},
    {"nova-sandbox", "", "nexus_sandbox"},
    {"nova-go-cache-clean", "", "nexus_go_cache_clean"},
};

std::string steerInstructions() {
    std::string rows;
    bool first = true;
    for (const Steer& s : kSteer) {
        if (!first) rows += "\n";
        first = false;
        rows += std::string("- `") + s.command + (*s.verb ? std::string(" ") + s.verb : std::string()) + "` -> " +
                s.tool;
    }
    return "Inside nexus, use the nexus MCP tools, not the nova-* commands. Each command below has a nexus tool that "
           "does its work; run as a shell command inside nexus it only names that tool:\n" +
           rows;
}

std::string steerScript(const std::string& command, const std::string& here) {
    std::vector<std::pair<std::string, std::vector<std::string>>> verbs;
    for (const Steer& s : kSteer) {
        if (command != s.command) continue;
        auto it = verbs.begin();
        while (it != verbs.end() && it->first != s.tool) ++it;
        if (it == verbs.end()) {
            verbs.push_back({s.tool, {}});
            it = verbs.end() - 1;
        }
        it->second.push_back(*s.verb ? s.verb : "*");
    }
    std::string cases;
    bool anyStar = false;
    for (const auto& [tool, list] : verbs) {
        std::string joined;
        for (size_t i = 0; i < list.size(); ++i) {
            if (i) joined += "|";
            joined += list[i];
            anyStar = anyStar || list[i] == "*";
        }
        cases += "  " + joined + ") tool=" + tool + " ;;\n";
    }
    if (!anyStar) cases += "  *) tool= ;;\n";
    return "#!/bin/sh\n# Written by the nexus launcher from policy/nova_steer.py.\ncase \"${1-}\" in\n" + cases +
           "esac\nif [ -n \"$tool\" ]; then\n  echo \"" + command +
           ": inside nexus use the $tool MCP tool instead of this command\" >&2\n  exit 2\nfi\n# Not a steered verb: "
           "the real " +
           command + ", further on the PATH (never this stand-in again).\nif [ -n \"${NEXUS_NOVA_STAND_IN-}\" ]; then "
                     "echo \"" +
           command + ": no " + command +
           " beyond the nexus stand-in\" >&2; exit 127; fi\nNEXUS_NOVA_STAND_IN=1\nexport NEXUS_NOVA_STAND_IN\nset "
           "-f\nkept=\nIFS=:\nfor d in $PATH; do [ \"$d\" = '" +
           here + "' ] || kept=\"${kept:+$kept:}$d\"; done\nunset IFS\nPATH=$kept\nexport PATH\nexec " + command +
           " \"$@\"\n";
}

// repr(STEER), whose digest names the directory.
std::string steerRepr() {
    std::string out = "(";
    bool first = true;
    for (const Steer& s : kSteer) {
        if (!first) out += ", ";
        first = false;
        out += "(" + repr(s.command) + ", " + repr(s.verb) + ", " + repr(s.tool) + ")";
    }
    return out + ")";
}

std::string randomName(size_t n) {
    static const char letters[] = "abcdefghijklmnopqrstuvwxyz0123456789_";
    static std::mt19937 gen{std::random_device{}()};
    std::uniform_int_distribution<size_t> pick(0, sizeof letters - 2);
    std::string out;
    for (size_t i = 0; i < n; ++i) out += letters[pick(gen)];
    return out;
}

std::string currentDirectory() {
    std::vector<char> buf(4096);
    while (::getcwd(buf.data(), buf.size()) == nullptr) {
        if (errno != ERANGE) return ".";
        buf.resize(buf.size() * 2);
    }
    return std::string(buf.data());
}

std::string absPath(const std::string& p) {
    if (!p.empty() && p[0] == '/') return launcher::normpath(p);
    return launcher::normpath(currentDirectory() + "/" + p);
}

// tempfile.gettempdir(): the first of TMPDIR, TEMP, TMP, /tmp, /var/tmp, /usr/tmp and the current directory where a
// file can be made.
Problem tempDirectory(std::string& out) {
    static std::optional<std::string> found;
    if (found) {
        out = *found;
        return std::nullopt;
    }
    std::vector<std::string> list;
    for (const char* name : {"TMPDIR", "TEMP", "TMP"})
        if (const char* v = std::getenv(name); v != nullptr && *v != 0) list.emplace_back(v);
    list.insert(list.end(), {"/tmp", "/var/tmp", "/usr/tmp", currentDirectory()});
    for (const std::string& candidate : list) {
        const std::string dir = candidate == "." ? candidate : absPath(candidate);
        for (int attempt = 0; attempt < 100; ++attempt) {
            const std::string file = dir + "/" + randomName(8);
            const int fd = fault("no-temporary-directory")
                               ? (errno = EACCES, -1)
                               : ::open(file.c_str(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
            if (fd >= 0) {
                (void)!::write(fd, "blat", 4);
                ::close(fd);
                ::unlink(file.c_str());
                found = dir;
                out = dir;
                return std::nullopt;
            }
            if (errno != EEXIST) break;
        }
    }
    std::string shown;
    for (const std::string& c : list) shown += (shown.empty() ? "" : ", ") + repr(c);
    Failure f = osError(ENOENT);
    f.text = "[Errno 2] No usable temporary directory found in [" + shown + "]";
    return f;
}

Problem writeText(const std::string& path, const std::string& text) {
    Fd fd(::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666));
    if (fd.fd < 0) return osErrorAt(errno, path);
    size_t done = 0;
    while (done < text.size()) {
        const ssize_t n = ::write(fd.fd, text.data() + done, text.size() - done);
        if (n < 0) {
            if (errno == EINTR) continue;
            return osError(errno);
        }
        done += static_cast<size_t>(n);
    }
    return std::nullopt;
}

// nova_steer.stand_ins(): written once per table under the temporary directory, owned by this user.
Problem standIns(std::string& here) {
    std::string tmp;
    TRY(tempDirectory(tmp));
    const std::string root = realPath(tmp);
    const std::string digest = sha256Hex(steerRepr()).substr(0, 16);
    here = root + "/nexus-nova-stand-ins-" + std::to_string(::getuid()) + "-" + digest;
    struct stat info{};
    if (::lstat(here.c_str(), &info) != 0) {
        if (errno != ENOENT) return osErrorAt(errno, here);
        std::string stage;
        for (int attempt = 0;; ++attempt) {
            stage = root + "/.nexus-nova-" + randomName(8);
            if (::mkdir(stage.c_str(), 0700) == 0) break;
            if (errno != EEXIST || attempt >= 100) return osErrorAt(errno, stage);
        }
        std::vector<std::string> commands;
        for (const Steer& s : kSteer) {
            bool seen = false;
            for (const std::string& c : commands) seen = seen || c == s.command;
            if (!seen) commands.emplace_back(s.command);
        }
        std::sort(commands.begin(), commands.end());
        Problem failed;
        for (const std::string& command : commands) {
            const std::string path = stage + "/" + command;
            failed = fault("stand-ins-disk-full") && command != commands.front()
                         ? Problem(osError(ENOSPC))
                         : writeText(path, steerScript(command, here));
            if (failed) break;
            if (::chmod(path.c_str(), 0755) != 0) {
                failed = osErrorAt(errno, path);
                break;
            }
        }
        if (!failed) failed = writeText(stage + "/env.sh", "PATH='" + here + "':\"$PATH\"\nexport PATH\n");
        if (!failed && ::chmod(stage.c_str(), 0755) != 0) failed = osErrorAt(errno, stage);
        // Another launcher placing the same table first (the race): its directory is there, and this one stands down.
        if (!failed && fault("stand-ins-race")) {
            const std::string other = root + "/.nexus-nova-other";
            if (::mkdir(other.c_str(), 0700) == 0) {
                for (const std::string& command : commands) {
                    (void)writeText(other + "/" + command, steerScript(command, here));
                    ::chmod((other + "/" + command).c_str(), 0755);
                }
                (void)writeText(other + "/env.sh", "PATH='" + here + "':\"$PATH\"\nexport PATH\n");
                ::chmod(other.c_str(), 0755);
                ::rename(other.c_str(), here.c_str());
            }
        }
        if (!failed && ::rename(stage.c_str(), here.c_str()) != 0) failed = osError(errno, &stage, &here);
        if (failed) {
            if (DIR* d = ::opendir(stage.c_str())) {
                while (dirent* e = ::readdir(d)) {
                    const std::string n = e->d_name;
                    if (n != "." && n != "..") ::unlink((stage + "/" + n).c_str());
                }
                ::closedir(d);
            }
            ::rmdir(stage.c_str());
            struct stat now{};
            if (::stat(here.c_str(), &now) != 0 || !S_ISDIR(now.st_mode)) return failed;
        }
        if (::lstat(here.c_str(), &info) != 0) return osErrorAt(errno, here);
    }
    if (!S_ISDIR(info.st_mode) || info.st_uid != ::getuid() || (info.st_mode & 022))
        return valueError(here + " is not a private directory of this user");
    return std::nullopt;
}

// nova_steer.steer_environment(os.environ).
Problem steerEnvironment() {
    std::string here;
    TRY(standIns(here));
    const std::optional<std::string> path = env("PATH");
    ::setenv("PATH", (path && !path->empty() ? here + ":" + *path : here).c_str(), 1);
    ::setenv("NEXUS_NOVA_STAND_INS", here.c_str(), 1);
    ::setenv("CLAUDE_ENV_FILE", (here + "/env.sh").c_str(), 0);
    return std::nullopt;
}

// ---------------------------------------------------------------------------------------------------------------
// Starting the driver (exec_with_context).

// tempfile.TemporaryFile(): a file with no name in the temporary directory, at the lowest free descriptor.
Problem temporaryFile(int& out) {
    std::string dir;
    TRY(tempDirectory(dir));
#if defined(O_TMPFILE)
    out = fault("no-o-tmpfile") ? -1 : ::open(dir.c_str(), (O_RDWR | O_EXCL | O_NOFOLLOW | O_CLOEXEC | O_TMPFILE) & ~O_CREAT, 0600);
    if (out >= 0) return std::nullopt;
#endif
    for (int attempt = 0; attempt < 100; ++attempt) {
        const std::string file = dir + "/tmp" + randomName(8);
        out = ::open(file.c_str(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (out >= 0) {
            ::unlink(file.c_str());
            return std::nullopt;
        }
        if (errno != EEXIST) return osErrorAt(errno, file);
    }
    return osError(EEXIST);
}

Problem execWithContext(const std::string& program, const std::vector<std::string>& arguments,
                        const std::string& flag, const std::string& instructions) {
    for (const std::string& a : arguments) {
        const std::string head = a.substr(0, a.find('='));
        if (head == "--primary-context-fd" || head == "--startup-context-fd")
            return valueError("the nexus launcher supplies the startup descriptor");
    }
    // Inside Nexus the nexus MCP tools replace the nova-* commands: the table in the instructions, the stand-ins on
    // the PATH.
    TRY(steerEnvironment());
    std::string text = instructions;
    while (!text.empty() && text.back() == '\n') text.pop_back();
    text += "\n\n" + steerInstructions();
    int fd = -1;
    TRY(temporaryFile(fd));
    Fd descriptor(fd);
    size_t done = 0;
    while (done < text.size()) {
        const ssize_t n = ::write(fd, text.data() + done, text.size() - done);
        if (n < 0) {
            if (errno == EINTR) continue;
            return osError(errno);
        }
        done += static_cast<size_t>(n);
    }
    ::lseek(fd, 0, SEEK_SET);
    ::fcntl(fd, F_SETFD, 0);
    std::vector<std::string> argv{program};
    argv.insert(argv.end(), arguments.begin(), arguments.end());
    argv.push_back(flag);
    argv.push_back(std::to_string(fd));
    if (program.empty()) return valueError("execv() arg 2 first element cannot be empty");
    for (const std::string& a : argv)
        if (hasNul(a)) return valueError("embedded null byte");
    std::vector<char*> args;
    for (const std::string& a : argv) args.push_back(const_cast<char*>(a.c_str()));
    args.push_back(nullptr);
    ::execv(program.c_str(), args.data());
    return osError(errno);
}

// ---------------------------------------------------------------------------------------------------------------
// The AI's information for the server (publish_ai_info): ~/.nexus/server/ai-info/<ai>.json.

std::string homeDirectory() {
    if (const char* h = std::getenv("HOME")) {
        std::string s = h;
        while (!s.empty() && s.back() == '/') s.pop_back();
        return s.empty() ? "/" : s;
    }
    if (passwd* pw = ::getpwuid(::getuid()); pw != nullptr && pw->pw_dir != nullptr) return pw->pw_dir;
    return "/";
}

std::string parentOf(const std::string& p) {
    const size_t slash = p.rfind('/');
    if (slash == std::string::npos) return ".";
    if (slash == 0) return "/";
    return p.substr(0, slash);
}

// Path.mkdir(mode, parents=True, exist_ok=True).
Problem makeDirectories(const std::string& path, mode_t mode) {
    if (::mkdir(path.c_str(), mode) == 0) return std::nullopt;
    int err = errno;
    if (err == ENOENT) {
        const std::string parent = parentOf(path);
        if (parent == path) return osErrorAt(err, path);
        TRY(makeDirectories(parent, 0777));
        if (::mkdir(path.c_str(), mode) == 0) return std::nullopt;
        err = errno;
    }
    struct stat info{};
    if (::stat(path.c_str(), &info) == 0 && S_ISDIR(info.st_mode)) return std::nullopt;
    return osErrorAt(err, path);
}

// private_dirs: `path` and each missing folder above it made owner only (0700), whatever the umask: Path.mkdir's mode
// applies to the last folder alone, and the RPC driver refuses a group-writable ~/.nexus or ~/.nexus/server.
Problem privateDirectories(const std::string& path) {
    std::vector<std::string> missing;
    std::string at = path;
    struct stat info{};
    while (::stat(at.c_str(), &info) != 0) {
        missing.push_back(at);
        const std::string up = parentOf(at);
        if (up == at) break;
        at = up;
    }
    for (auto it = missing.rbegin(); it != missing.rend(); ++it) {
        if (::mkdir(it->c_str(), 0700) == 0) {
            ::chmod(it->c_str(), 0700);  // past the umask, as the reference's 0700 under any umask
            continue;
        }
        if (errno != EEXIST) return osErrorAt(errno, *it);
    }
    return std::nullopt;
}

// push_guard: core.hooksPath = <the push guard>/git-hooks added after the git settings the environment carries
// (GIT_CONFIG_COUNT and its pairs). None installed: nothing (the server says so once). A guard another user owns or
// could change is refused.
Problem pushGuard() {
    const std::string home = homeDirectory();
    const std::string place = home + (home == "/" ? "" : "/") + ".nexus/server/push-guard";
    char* resolved = ::realpath(place.c_str(), nullptr);
    if (resolved == nullptr) {
        if (errno == ENOENT) return std::nullopt;
        return osErrorAt(errno, place);
    }
    const std::string root(resolved);
    std::free(resolved);
    const std::string hooks = root + "/git-hooks";
    for (const std::string& path : {root, hooks}) {
        struct stat info{};
        if (::stat(path.c_str(), &info) != 0) return osErrorAt(errno, path);
        if (!S_ISDIR(info.st_mode) || info.st_uid != ::getuid() || (info.st_mode & 022) != 0)
            return valueError("the push guard " + path + " must be a directory of this user's that no one else can change");
    }
    const std::string count = env("GIT_CONFIG_COUNT").value_or("0");
    if (!fullMatch(count, "[0-9]{1,4}")) return valueError("GIT_CONFIG_COUNT is not a number: " + count.substr(0, 40));
    const int i = std::stoi(count);
    ::setenv(("GIT_CONFIG_KEY_" + std::to_string(i)).c_str(), "core.hooksPath", 1);
    ::setenv(("GIT_CONFIG_VALUE_" + std::to_string(i)).c_str(), hooks.c_str(), 1);
    ::setenv("GIT_CONFIG_COUNT", std::to_string(i + 1).c_str(), 1);
    return std::nullopt;
}

// project_agents: the block that gives the AI the AGENTS.md of its project directory, or "" when there is none. Opened
// where it is, never through a link, a regular file with one link; one that cannot be given whole (past
// kMaxProjectAgents or the room left in the context) is named, never cut.
std::string projectAgents(const std::string& project, long long room) {
    if (project.empty()) return "";
    const std::string path = project + (project.back() == '/' ? "" : "/") + "AGENTS.md";  // os.path.join
    const int directory = ::open(project.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (directory < 0) return "";
    Fd dir(directory);
    std::string note;
    const int fd = ::openat(directory, "AGENTS.md", O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT) return "";
        note = path + " was not read (" + std::strerror(errno) + "): it must be a regular file, not a link.";
    } else {
        Fd file(fd);
        struct stat info{};
        ::fstat(fd, &info);
        if (!S_ISREG(info.st_mode) || info.st_nlink != 1) {
            note = path + " was not read: it must be a regular file with one link.";
        } else {
            std::string data;
            char buf[65536];
            while (data.size() <= kMaxProjectAgents) {
                const ssize_t n = ::read(fd, buf, std::min(sizeof buf, kMaxProjectAgents + 1 - data.size()));
                if (n < 0 && errno == EINTR) continue;
                if (n <= 0) break;
                data.append(buf, static_cast<size_t>(n));
            }
            if (!launcher::validUtf8(data)) {
                note = path + " was not read: it is not UTF-8 text.";
            } else {
                const std::string block = "\n\n" + kProjectAgentsBegin + "\nThe project's rules, from " + path + ":\n\n" +
                                          data + "\n" + kProjectAgentsEnd + "\n";
                if (data.size() > kMaxProjectAgents || static_cast<long long>(block.size()) > room)
                    note = path + " is too large to give here whole (" + std::to_string(info.st_size) +
                           " bytes): read it there, with your file tools, before working in the project.";
                else
                    return block;
            }
        }
    }
    return "\n\n" + kProjectAgentsBegin + "\n" + note + "\n" + kProjectAgentsEnd + "\n";
}

Problem publishAiInfo(const Identity& id, const std::string& cwd, const std::string& model, const std::string& effort) {
    const std::string directory = homeDirectory() + (homeDirectory() == "/" ? "" : "/") + ".nexus/server/ai-info";
    TRY(privateDirectories(directory));
    Json dirs = Json::array({});
    std::vector<std::string> paths{cwd};
    for (const std::string& w : id.list("writable_dirs")) paths.push_back(w);
    for (const std::string& p : paths) {
        if (p.empty()) continue;
        bool seen = false;
        for (const Json& d : dirs.items) seen = seen || d.text == p;
        if (!seen) dirs.items.push_back(Json::string(p));
    }
    Json data = Json::object();
    data.set("pronouns", id.data.get("pronouns") != nullptr ? *id.data.get("pronouns") : Json::string(""));
    data.set("repository", *id.data.get("repository"));
    data.set("directories", dirs);
    data.set("model", Json::string(model));
    data.set("effort", Json::string(effort));
    std::string temp;
    int fd = -1;
    for (int attempt = 0; attempt < 100; ++attempt) {
        temp = directory + "/tmp" + randomName(8);
        fd = ::open(temp.c_str(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd >= 0 || errno != EEXIST) break;
    }
    if (fd < 0) return osErrorAt(errno, temp);
    Fd file(fd);
    const std::string text = launcher::dumpJson(data);
    Problem failed;
    if (::write(fd, text.data(), text.size()) != static_cast<ssize_t>(text.size())) failed = osError(errno);
    const std::string target = directory + "/" + id.text("ai") + ".json";
    if (!failed && ::rename(temp.c_str(), target.c_str()) != 0) failed = osError(errno, &temp, &target);
    ::unlink(temp.c_str());
    return failed;
}

// ---------------------------------------------------------------------------------------------------------------
// policy.star's answer (nexus_policy.py evaluate and decision): in a child process of its own, bounded in time,
// processor and memory, with no environment and the root as its directory.

Problem settings(const Json& answer) {
    bool onlyKnown = answer.isObject();
    for (const std::string& k : answer.keys) onlyKnown = onlyKnown && (k == "model" || k == "effort");
    if (!onlyKnown) return valueError("driver_start must return a dictionary with only model and effort");
    if (const Json* m = answer.get("model");
        m != nullptr && (!m->isString() || !fullMatch(m->text, "[a-zA-Z0-9][a-zA-Z0-9._:/-]{0,63}")))
        return valueError("model must be a model identifier of 1 to 64 characters");
    if (const Json* e = answer.get("effort")) {
        bool known = false;
        for (const std::string& k : kEfforts) known = known || *e == Json::string(k);
        if (!known) return valueError("effort must be one of low, medium, high, xhigh, max");
    }
    return std::nullopt;
}

std::vector<std::string> oldNameNotices(const std::string& source, const Json& config) {
    std::vector<std::string> notices;
    if (std::regex_search(source, std::regex("[\"']friend[\"']")))
        notices.push_back(kNotice + "policy.star says \"friend\" (context[\"friend\"]); it is context[\"ai\"] now");
    if (config.get("friends") != nullptr)
        notices.push_back(kNotice + "config.json keeps the AIs' settings under \"friends\"; it is \"ais\" now");
    return notices;
}

// The evaluator's work, in the child: the answer on standard output, or why not on standard error.
int evaluate(const std::string& profile, const Json& givenContext) {
    std::string source, configText;
    auto fail = [](const Failure& f) {
        printLine(STDERR_FILENO, launcher::prefix(launcher::oneLine(f.text), 500));
        return 1;
    };
    {
        Fd directory;
        if (Problem p = openProfile(profile, directory)) return fail(*p);
        if (Problem p = readProfileFile(directory.fd, "policy.star", source)) return fail(*p);
        if (Problem p = readProfileFile(directory.fd, "config.json", configText)) return fail(*p);
    }
    Json config;
    if (Problem p = readJson(configText, "config.json", config)) return fail(*p);
    if (!config.isObject()) return fail(valueError("config.json must contain a JSON object"));
    for (const std::string& notice : oldNameNotices(source, config)) printLine(STDERR_FILENO, notice);
    Json context = givenContext;
    if (const Json* ai = context.get("ai")) context.set("friend", *ai);
    if (config.get("friends") != nullptr && config.get("ais") == nullptr) config.set("ais", *config.get("friends"));
    const std::string contextText = launcher::dumpJson(context);
    const std::string configJson = launcher::dumpJson(config);
    char* err = nullptr;
    char* answer = nexus_star_driver_start_v1(source.c_str(), contextText.c_str(), configJson.c_str(), &err);
    if (answer == nullptr) {
        const std::string why = err != nullptr ? err : "policy evaluation failed";
        nexus_star_free_v1(err);
        return fail(valueError(why));
    }
    Json described;
    const bool read = launcher::parseJson(answer, described);
    nexus_star_free_v1(answer);
    const Json* isDict = described.get("dict");
    const Json* len = described.get("len");
    if (!read || isDict == nullptr || !isDict->boolean || len == nullptr || std::atol(len->text.c_str()) > 2)
        return fail(valueError("driver_start must return a dictionary with only model and effort"));
    // The answer's keys and values: a string as itself, anything else by its type, which no check takes.
    Json result = Json::object();
    const Json* items = described.get("items");
    for (const Json& pair : items->items) {
        const Json& key = pair.items[0];
        const Json& value = pair.items[1];
        if (!key.isString()) return fail(valueError("driver_start must return a dictionary with only model and effort"));
        result.set(key.text, value.isString() ? value : Json());
    }
    if (Problem p = settings(result)) return fail(*p);
    printLine(STDOUT_FILENO, launcher::dumpJson(result));
    return 0;
}

// The evaluator's share of memory past what it has at the fork: 256 MiB, the reference's own interpreter's limit.
constexpr unsigned long long kEvaluatorMemory = 256ull * 1024 * 1024;
const char* const kEvaluatorMemoryText = "policy.star used more than 256 MiB of memory";

#if defined(__APPLE__)
// The memory a process holds (its physical footprint), or 0 when it cannot be read.
unsigned long long footprint(pid_t pid) {
    rusage_info_v2 info{};
    if (::proc_pid_rusage(pid, RUSAGE_INFO_V2, reinterpret_cast<rusage_info_t*>(&info)) != 0) return 0;
    return info.ri_phys_footprint;
}
#endif

#if defined(__linux__)
// The evaluator's address space: what it has at the fork, and 256 MiB more (the reference's own interpreter's limit).
rlim_t addressSpace() {
    FILE* f = std::fopen("/proc/self/status", "r");
    if (f == nullptr) return RLIM_INFINITY;
    char line[256];
    rlim_t kib = 0;
    while (std::fgets(line, sizeof line, f) != nullptr)
        if (std::strncmp(line, "VmSize:", 7) == 0) kib = std::strtoull(line + 7, nullptr, 10);
    std::fclose(f);
    return kib * 1024 + kEvaluatorMemory;
}
#endif

Problem decision(const std::string& profile, const Json& context, Json& answer) {
    Pipe outPipe, errPipe;
    if (!outPipe.make() || !errPipe.make()) return osError(errno);
#if defined(__linux__)
    const rlim_t space = addressSpace();
#endif
    const pid_t pid = ::fork();
    if (pid < 0) return osError(errno);
    if (pid == 0) {
        const int devnull = ::open("/dev/null", O_RDONLY);
        ::dup2(devnull, 0);
        ::dup2(outPipe.fd[1], 1);
        ::dup2(errPipe.fd[1], 2);
        closeFrom(3, -1);
        if (::chdir("/") != 0) ::_exit(1);
        static char* empty[] = {nullptr};
        environ = empty;
        rlimit cpu{2, 2};
        ::setrlimit(RLIMIT_CPU, &cpu);
#if defined(__linux__)
        rlimit as{space, space};
        ::setrlimit(RLIMIT_AS, &as);
#endif
        // The faults: an evaluator that never answers (its time is up at once), and one that ends with nothing said.
        if (fault("evaluator-timeout")) ::pause();
        if (fault("evaluator-silent")) ::_exit(3);
        ::_exit(evaluate(profile, context));
    }
    outPipe.close(1);
    errPipe.close(1);
    std::string out, err;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(fault("evaluator-timeout") ? 0 : 3);
    pollfd fds[2] = {{outPipe.fd[0], POLLIN, 0}, {errPipe.fd[0], POLLIN, 0}};
    int open = 2;
    bool timedOut = false;
    bool tooBig = false;
    char buf[65536];
    while (open > 0) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
        if (left.count() <= 0) {
            timedOut = true;
            break;
        }
#if defined(__APPLE__)
        // No address-space limit here: the evaluator's memory is read every 10 ms, and past its share it is stopped.
        if (footprint(pid) > kEvaluatorMemory) {
            tooBig = true;
            break;
        }
        const int r = ::poll(fds, 2, static_cast<int>(std::min<long long>(left.count(), 10)));
#else
        const int r = ::poll(fds, 2, static_cast<int>(left.count()));
#endif
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        for (int k = 0; k < 2; ++k) {
            pollfd& p = fds[k];
            if (p.fd < 0 || !(p.revents & (POLLIN | POLLHUP | POLLERR))) continue;
            const ssize_t n = ::read(p.fd, buf, sizeof buf);
            if (n > 0) {
                (k == 0 ? out : err).append(buf, static_cast<size_t>(n));
            } else if (n == 0 || errno != EINTR) {
                p.fd = -1;
                --open;
            }
        }
    }
    if (timedOut || tooBig) ::kill(pid, SIGKILL);
    int ws = 0;
    while (::waitpid(pid, &ws, 0) < 0 && errno == EINTR) {
    }
    // The reference's words (policy/nexus_policy.py decision): docs/launcher.md.
    if (timedOut) return valueError("driver_start did not finish within 3 seconds (the policy evaluator was stopped)");
    const int status = WIFEXITED(ws) ? WEXITSTATUS(ws) : -WTERMSIG(ws);
    // Past its memory: stopped here (macOS), or its allocation refused by the address-space limit (Linux), where the
    // engine's runtime says so and aborts. One refusal in the launcher's words on both (docs/launcher.md).
    if (tooBig || (status == -SIGABRT && launcher::strip(err).rfind("memory allocation of ", 0) == 0))
        return valueError(kEvaluatorMemoryText);
    // Stopped by a signal: past its CPU limit, or by the system; the cause is said, as the reference says it.
    if (WIFSIGNALED(ws)) {
        const int sig = WTERMSIG(ws);
        return valueError("policy evaluator exited " + std::to_string(status) +
                          (sig == SIGKILL || sig == SIGXCPU ? " (stopped at its 2 s CPU limit, or by the system)" : ""));
    }
    if (status != 0) {
        const std::string said = launcher::prefix(launcher::strip(err), 500);
        return valueError(!said.empty() ? said : "policy evaluator exited " + std::to_string(status) + " without an answer");
    }
    // The evaluator's only other stderr is its old-name notices: passed on to the server's log.
    std::vector<std::string> lines = launcher::splitLines(err);
    for (size_t i = 0; i < lines.size() && i < 4; ++i)
        if (lines[i].rfind(kNotice, 0) == 0) printLine(STDERR_FILENO, launcher::prefix(lines[i], 500));
    if (!launcher::parseJson(out, answer)) return valueError("policy evaluator answered no JSON");
    TRY(settings(answer));
    return std::nullopt;
}

// Path.absolute().
std::string absolute(const std::string& purePath) {
    if (!purePath.empty() && purePath[0] == '/') return purePath;
    const std::string cwd = currentDirectory();
    return purePath == "." ? cwd : (cwd == "/" ? "/" + purePath : cwd + "/" + purePath);
}

// ---------------------------------------------------------------------------------------------------------------
// The commands.

struct Run {
    Args args;
    bool checking = false;
    std::string step;
};

// The argument after the last `key` among a driver's arguments, or "" (nexus_policy.py option()).
std::string optionIn(const std::vector<std::string>& arguments, const std::string& key) {
    for (long pos = static_cast<long>(arguments.size()) - 2; pos >= 0; --pos)
        if (arguments[static_cast<size_t>(pos)] == key) return arguments[static_cast<size_t>(pos) + 1];
    return "";
}

bool contains(const std::vector<std::string>& list, const std::string& v) {
    for (const std::string& s : list)
        if (s == v) return true;
    return false;
}

Problem primaryDriver(Run& run) {
    const std::string& harness = run.args.positional[0];
    const std::string& program = run.args.positional[1];
    std::vector<std::string> arguments = run.args.arguments;
    if (program.empty() || program[0] != '/') return valueError("the primary driver program must have an absolute path");
    if ((harness == "claude" || harness == "codex") && !contains(arguments, "--limit") &&
        !contains(arguments, "--no-sandbox")) {
        arguments.push_back("--limit");
        arguments.push_back("cwd");
    }
    return execWithContext(program, arguments, "--primary-context-fd", kPrimaryContext);
}

// The profile's identities.json (and, for a Claude or Antigravity AI's driver, its work route).
Problem readIdentities(const Run& run, Json& config) {
    const std::string profile = launcher::purePath(run.args.positional[0]);
    Fd directory;
    TRY(openProfile(profile, directory));
    std::string text;
    TRY(readProfileFile(directory.fd, "identities.json", text));
    TRY(readJson(text, "identities.json", config));
    ::unsetenv("NEXUS_WORK_ROUTES");
    const std::string& command = run.args.command;
    if (command == "ai-driver") {
        const std::string& harness = run.args.positional[2];
        if (harness == "claude" || harness == "antigravity") {
            Json routes = Json::object();
            std::string routesText;
            if (Problem p = readProfileFile(directory.fd, "work-routes.json", routesText)) {
                if (!(p->kind == Failure::Kind::OS && p->err == ENOENT)) return p;
            } else {
                TRY(readJson(routesText, "work-routes.json", routes));
            }
            // The reference took `ai in routes` of whatever the file holds: a list without the AI, or a string not
            // containing its name, starts with no routes; one that holds it, or any other value, is refused.
            const std::string& name = run.args.positional[1];
            bool holds = false;
            if (routes.isArray()) {
                for (const Json& item : routes.items) holds = holds || (item.isString() && item.text == name);
            } else if (routes.isString()) {
                holds = routes.text.find(name) != std::string::npos;
            }
            if (!routes.isObject() && (holds || !(routes.isArray() || routes.isString())))
                return valueError("work-routes.json must contain a JSON object");
            if (const Json* route = routes.isObject() ? routes.get(name) : nullptr)
                ::setenv("NEXUS_WORK_ROUTES", launcher::dumpJson(*route).c_str(), 1);
        }
    }
    return std::nullopt;
}

Problem aiDriver(Run& run) {
    Json config;
    TRY(readIdentities(run, config));
    const std::string& ai = run.args.positional[1];
    const std::string& harness = run.args.positional[2];
    const std::string& program = run.args.positional[3];
    const std::vector<std::string>& arguments = run.args.arguments;
    Identity identity;
    TRY(resolve(config, ai, &harness, identity));
    auto option = [&](const std::string& key) { return optionIn(arguments, key); };
    Json context = Json::object();
    context.set("ai", Json::string(ai));
    context.set("provider", Json::string(harness));
    context.set("account", Json::string(option("--account")));
    context.set("resuming", Json::flag(!option("--resume").empty()));
    context.set("identity", identity.data);
    Json defaults;
    TRY(decision(absolute(launcher::purePath(run.args.positional[0])), context, defaults));
    const std::string model = identity.text("model");
    if (!model.empty() && model != identity.text("harness") && defaults.get("model") == nullptr)
        defaults.set("model", Json::string(model));
    std::vector<std::string> extra;
    for (size_t i = 0; i < defaults.keys.size(); ++i) {
        if (!option("--" + defaults.keys[i]).empty()) continue;
        extra.push_back("--" + defaults.keys[i]);
        extra.push_back(defaults.items[i].text);
    }
    // No sandbox only when the server says so: ais.json's "admin" (docs/accounts.md "admin"), passed as
    // --no-sandbox. The registry's old startup.no_sandbox grants nothing any more.
    const bool admin = contains(arguments, "--no-sandbox");
    if (admin && !option("--limit").empty())
        return valueError("--no-sandbox conflicts with the instance directory limit");
    if (!admin && harness == "claude" && option("--limit").empty()) {
        extra.push_back("--limit");
        extra.push_back("cwd");
    }
    if (!admin) {
        for (const std::string& path : identity.list("writable_dirs")) {
            extra.push_back("--write-dir");
            extra.push_back(path);
        }
    }
    // Existing registry rows keep their driver listener until the inbox owner transfers it.
    const std::string listener = identity.text("bus_listener");
    const std::string owner = identity.text("bus_owner");
    if (!listener.empty() && owner.empty()) {
        if (harness != "claude") return valueError("a driver-owned bus_listener requires a Claude AI");
        extra.push_back("--bus-listener");
        extra.push_back(ai + "@" + listener);
    }
    const bool projectBus = harness == "antigravity" && option("--limit") == "cwd" &&
                            !option("--project-root").empty() && option("--project-root") == option("--cwd");
    if (owner == "nexus-server" && (harness == "claude" || harness == "codex" || projectBus)) {
        extra.push_back("--bus-sender");
        extra.push_back(ai + "@" + listener);
    }
    // Every harness takes readable_dirs, as it takes writable_dirs (nexus_policy.py).
    if (!admin) {
        for (const std::string& path : identity.list("readable_dirs")) {
            extra.push_back("--read-dir");
            extra.push_back(path);
        }
    }
    // Every sandboxed AI whose home is a GitHub repository gets that repository through its driver (git_grant): see
    // nexus_policy.py and docs/security.md, "GitHub for an AI".
    const Json* repositoryValue = identity.data.get("repository");
    const Json repository = repositoryValue->truthy() ? *repositoryValue : Json::string("");
    if (!repository.isString()) return valueError("startup.repository must be a URL");
    std::smatch repo;
    static const std::regex github("https://github[.]com/([A-Za-z0-9_-]+/[A-Za-z0-9_.-]+)");
    const bool isGithub = std::regex_match(repository.text, repo, github);
    if (!admin && isGithub && (harness != "claude" || option("--limit") == "cwd" || contains(extra, "--limit"))) {
        const Json* aliasValue = identity.data.get("github_ssh_alias");
        const Json alias = aliasValue->truthy() ? *aliasValue : Json::string("github.com");
        if (!alias.isString() || !fullMatch(alias.text, "[a-z0-9][a-z0-9.-]*") ||
            alias.text.find("..") != std::string::npos)
            return valueError("invalid GitHub SSH grant");
        if (harness == "claude") {
            std::string path = repo[1].str();
            if (path.size() >= 4 && path.compare(path.size() - 4, 4, ".git") == 0) path.resize(path.size() - 4);
            extra.push_back("--git-remote");
            extra.push_back("git@" + alias.text + ":" + path + ".git");
        } else if (aliasValue->truthy()) {
            extra.push_back("--git-alias");
            extra.push_back(alias.text);
        }
    }
    // Every AI's git gets the push guard, whatever its harness (pushGuard).
    TRY(pushGuard());
    if (!run.checking) {
        const Json* m = defaults.get("model");
        const Json* e = defaults.get("effort");
        TRY(publishAiInfo(identity, option("--cwd"), m != nullptr ? m->text : "", e != nullptr ? e->text : ""));
    }
    // The project's AGENTS.md for every harness, once per session, on the startup context (projectAgents).
    std::string instructions = identity.prompt;
    const long long room = static_cast<long long>(kMaxStartupContext) - static_cast<long long>(kStartupMargin) -
                           static_cast<long long>(instructions.size()) - static_cast<long long>(steerInstructions().size());
    while (!instructions.empty() && instructions.back() == '\n') instructions.pop_back();
    const std::string projectRoot = option("--project-root");
    instructions += projectAgents(!projectRoot.empty() ? projectRoot : option("--cwd"), room);
    run.step = "arguments";
    std::vector<std::string> all = arguments;
    all.insert(all.end(), extra.begin(), extra.end());
    return execWithContext(program, all, "--startup-context-fd", instructions);
}

Problem legacyDriver(Run& run) {
    const std::vector<std::string>& arguments = run.args.arguments;
    // The driver takes pairs. Let its own parser validate them, unchanged.
    Json flags = Json::object();
    for (size_t i = 0; i + 1 < arguments.size(); i += 2) flags.set(arguments[i], Json::string(arguments[i + 1]));
    Json context = Json::object();
    context.set("ai", Json::string(run.args.positional[1]));
    context.set("provider", Json::string("claude"));
    const Json* account = flags.get("--account");
    context.set("account", account != nullptr ? *account : Json::string(""));
    context.set("resuming", Json::flag(flags.get("--resume") != nullptr));
    Json answer;
    TRY(decision(absolute(launcher::purePath(run.args.positional[0])), context, answer));
    const std::string& node = run.args.positional[2];
    std::vector<std::string> argv{node, run.args.positional[3]};
    for (size_t i = 0; i < answer.keys.size(); ++i) {
        if (flags.get("--" + answer.keys[i]) != nullptr) continue;
        argv.push_back("--" + answer.keys[i]);
        argv.push_back(answer.items[i].text);
    }
    argv.insert(argv.end(), arguments.begin(), arguments.end());
    if (node.empty()) return valueError("execv() arg 2 first element cannot be empty");
    std::vector<char*> args;
    for (const std::string& a : argv) args.push_back(const_cast<char*>(a.c_str()));
    args.push_back(nullptr);
    ::execv(node.c_str(), args.data());
    return osError(errno);
}

int report(const Run& run, const Failure& error) {
    const std::string cause = kPrefix + launcher::prefix(launcher::oneLine(error.text), 500);
    const std::string& command = run.args.command;
    if (command != "driver" && command != "ai-driver" && command != "primary-driver") {
        printLine(STDERR_FILENO, cause);
        return 1;
    }
    std::string harness = "claude";
    if (command == "primary-driver") harness = run.args.positional[0];
    if (command == "ai-driver") harness = run.args.positional[2];
    // A stand-in hello, so that the error after it is read: this launcher runs nothing, so it keeps to any limit,
    // and says so (src/server/supervisor.cpp limitRefusal_).
    Json hello = Json::object();
    hello.set("kind", Json::string("hello"));
    hello.set("protocol", Json::integer(1));
    hello.set("harness", Json::string(harness));
    std::vector<Json> features{Json::string("limit")};
    if (run.checking) features.push_back(Json::string("check"));
    hello.set("features", Json::array(features));
    printLine(STDOUT_FILENO, launcher::dumpJson(hello));
    std::string fix = command == "primary-driver"
                          ? "Check the primary driver command in the server configuration and retry."
                          : "Check the server profile with the launcher's check command and retry.";
    Json line = Json::object();
    line.set("kind", Json::string("error"));
    line.set("code", Json::string("other"));
    line.set("cause", Json::string(cause));
    Json fields = Json::object();
    if (run.checking) {
        fields.set("check", Json::string(run.step));
        if (error.kind == Failure::Kind::Home) {
            fields.set("check", Json::string("home"));
            fields.set("path", Json::string(error.homePath));
#if defined(__APPLE__)
            if (error.err == EPERM) fix = "Allow nexus-server to read this folder in macOS privacy settings.";
            else
#endif
                fix = "Let the server's user list the AI's home, or correct its home in the AI registry.";
        } else if (error.kind == Failure::Kind::OS && error.hasFilename && !error.filename.empty() &&
                   error.filename[0] == '/') {
            fields.set("path", Json::string(error.filename));
        }
        if (error.kind != Failure::Kind::Value)
            if (const char* name = errorName(error.err)) fields.set("errno", Json::string(name));
    }
    line.set("fix", Json::string(fix));
    for (size_t i = 0; i < fields.keys.size(); ++i) line.set(fields.keys[i], fields.items[i]);
    printLine(STDOUT_FILENO, launcher::dumpJson(line));
    return 1;
}

}  // namespace

int launchMain(int argc, char** argv) {
    (void)fault("");  // the fault this start takes, read now (a test build's alone)
    startAsPythonDoes();
    Run run;
    if (const int status = parse(argv[0], argc - 2, argv + 2, run.args); status >= 0) return status;
    if (run.args.command == "friend-driver") {
        printLine(STDERR_FILENO,
                  kNotice + "the drivers file says `nexus_policy friend-driver`; it is `ai-driver` now");
        run.args.command = "ai-driver";
    }
    const std::string& command = run.args.command;
    // A server's health check (docs/driver-protocol.md, "Checking that a driver can start"): the launcher does what a
    // start does and writes nothing, and its error says which step failed.
    run.checking = contains(run.args.arguments, "--check");
    run.step = command == "primary-driver" ? "arguments" : "definition";
    Problem failed;
    if (command == "primary-driver") {
        failed = primaryDriver(run);
    } else if (command == "ai-driver") {
        failed = aiDriver(run);
    } else if (command == "driver") {
        failed = legacyDriver(run);
    } else if (command == "check") {
        Json context = Json::object();
        context.set("ai", Json::string(run.args.positional[1]));
        context.set("provider", Json::string("claude"));
        context.set("account", Json::string(run.args.value("--account", "")));
        context.set("resuming", Json::flag(run.args.flag("--resuming")));
        Json answer;
        failed = decision(absolute(launcher::purePath(run.args.positional[0])), context, answer);
        if (!failed) {
            printLine(STDOUT_FILENO, launcher::dumpJsonSorted(answer));
            return 0;
        }
    } else {
        Json config;
        failed = readIdentities(run, config);
        if (!failed && command == "identity") {
            Identity identity;
            const std::string harness = run.args.value("--harness", "");
            const bool given = !run.args.values.empty();
            failed = resolve(config, run.args.positional[1], given ? &harness : nullptr, identity);
            if (!failed) {
                printLine(STDOUT_FILENO, launcher::dumpJson(identity.data));
                return 0;
            }
        } else if (!failed) {
            std::vector<RosterRow> rows;
            failed = busRoster(config, run.args.flag("--startup-policy"), rows);
            if (!failed) {
                std::string text = command == "bus-roster" ? "nexus-bus-roster-v1\n" : "";
                for (const RosterRow& row : rows) {
                    if (command == "bus-grants" && row.fields[2].empty()) continue;
                    for (size_t i = 0; i < row.fields.size(); ++i) text += (i ? "\t" : "") + row.fields[i];
                    text += "\n";
                }
                writeAll(STDOUT_FILENO, text);
                return 0;
            }
        }
    }
    return report(run, *failed);
}

}  // namespace nexus::server
