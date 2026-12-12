// Setup: the first install from a build tree (server/setup.h, docs/setup.md).

#include "server/setup.h"

#include "accounts/product_names.h"
#include "accounts/registry.h"
#include "server/build_manifest.h"
#include "server/builds.h"
#include "server/home.h"
#include "server/sha256.h"
#include "server/install.h"
#include "server/supervision.h"
#include "wsl_version.h"

#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>
#include <tuple>

namespace fs = std::filesystem;

namespace nexus::server::setup {

namespace {

const char* const kStageName = "setup-stage";
const char* const kRecordName = "setup";
const char* const kVenvName = "venv";
const char* const kClientLabel = "com.robotgamedevelopers.nexus-client";

// The helpers a build has in bin/ beside the program (docs/builds.md), and the folder of the source whose LICENSE goes
// beside each as <name>.LICENSE ("" for none).
const std::vector<std::pair<std::string, std::string>> kHelpers = {
    {"nexus-roadmap", "roadmap"}, {"nexus-cairn", "cairn"},     {"nexus-reserve", "reserve"},
    {"nexus-tools", "toolkit"},   {"nexus-sandbox", "sandbox"}, {"nexus-secrets", "secrets"},
    {"nexus-config", "config"},   {"nexus-sprint", "sprint"},   {"nexus-nova", ""},
    {"nexus-sops", ""},           {"nexus-age-keygen", ""},     {"nexus-policy", ""},
    {"nexus-claude-auth", ""},
};

const std::vector<std::string> kHarnesses = {"claude", "codex", "antigravity", "grok", "muse", "mock"};

// The program each harness other than claude runs, as found on the PATH when --binary does not name it.
std::string harnessProgram(const std::string& harness) {
    if (harness == "antigravity") return "agy";
    return harness;
}

bool readFile(const std::string& path, std::string* out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::ostringstream all;
    all << in.rdbuf();
    *out = all.str();
    return true;
}

} // namespace

bool writeFile(const std::string& path, const std::string& text, mode_t mode, std::string* why,
               const FinishCalls& calls) {
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    if (ec) {
        *why = "cannot make " + fs::path(path).parent_path().string() + ": " + ec.message();
        return false;
    }
    const std::string tmp = path + ".setup-tmp";
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    if (fd < 0) {
        *why = "cannot write " + tmp + ": " + std::strerror(errno);
        return false;
    }
    std::size_t done = 0;
    while (done < text.size()) {
        const ssize_t n = ::write(fd, text.data() + done, text.size() - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            *why = "cannot write " + tmp + ": " + std::strerror(errno);
            ::close(fd);
            ::unlink(tmp.c_str());
            return false;
        }
        done += static_cast<std::size_t>(n);
    }
    if (calls.fchmod(fd, mode) != 0 || calls.fsync(fd) != 0) {
        *why = "cannot finish " + tmp + ": " + std::strerror(errno);
        ::close(fd);
        ::unlink(tmp.c_str());
        return false;
    }
    if (::close(fd) != 0) {
        *why = "cannot finish " + tmp + ": " + std::strerror(errno);
        ::unlink(tmp.c_str());
        return false;
    }
    if (::rename(tmp.c_str(), path.c_str()) != 0) {
        *why = "cannot rename " + tmp + " to " + path + ": " + std::strerror(errno);
        ::unlink(tmp.c_str());
        return false;
    }
    return true;
}

namespace {

bool exists(const std::string& path) {
    struct stat st{};
    return ::lstat(path.c_str(), &st) == 0;
}

bool executable(const std::string& path) { return ::access(path.c_str(), X_OK) == 0; }

std::string trimSlash(std::string s) {
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    return s;
}

bool hasSpace(const std::string& s) {
    return std::any_of(s.begin(), s.end(), [](unsigned char c) { return c == ' ' || c == '\t' || c < 0x20; });
}

std::string jsonString(const std::string& s) {
    std::string out = "\"";
    for (const unsigned char c : s) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += static_cast<char>(c);
        } else if (c < 0x20) {
            char buf[8];
            std::snprintf(buf, sizeof buf, "\\u%04x", c);
            out += buf;
        } else {
            out += static_cast<char>(c);
        }
    }
    return out + "\"";
}

std::string jsonArray(const std::vector<std::string>& words) {
    std::string out = "[";
    for (std::size_t i = 0; i < words.size(); ++i) out += (i ? "," : "") + jsonString(words[i]);
    return out + "]";
}

std::string lastLines(const std::string& text, std::size_t n) {
    std::vector<std::string> lines;
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);) lines.push_back(line);
    std::string out;
    for (std::size_t i = lines.size() > n ? lines.size() - n : 0; i < lines.size(); ++i) out += "\n    " + lines[i];
    return out;
}

// The first line of a program's output, without its line end (a Windows program's \r\n included).
std::string firstLine(const std::string& text) {
    std::string line = text.substr(0, text.find('\n'));
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
    return line;
}

// The Run key of the person's Windows login, where the window is started at login (as macOS's client launch agent).
const char* const kRunKey = "HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Run";
const char* const kRunValue = "Nexus";

// One step of the run, and what it says.
struct Step {
    const Context& ctx;
    const Options& o;
    Ports& ports;
    Result& r;

    void did(const std::string& line) { r.out.push_back((o.dryRun ? "would: " : "") + line); }
    void note(const std::string& line) { r.out.push_back(line); }
    int fail(int code, const std::string& line) {
        r.err.push_back(line);
        r.exit = code;
        return code;
    }
};

// What each missing program is, and how to install it with no root.
std::string installHint(const std::string& program, bool macos) {
    if (program == "node" || program == "npm")
        return macos ? "Node.js 20 or newer: `brew install node`"
                     : "Node.js 20 or newer, with no root: `curl -fsSL https://nodejs.org/dist/v22.21.1/"
                       "node-v22.21.1-linux-x64.tar.xz | tar -xJ -C ~/.local --strip-components=1` (arm64: "
                       "node-v22.21.1-linux-arm64)";
    if (program == "python")
        return "Python 3.11 or newer for the drivers' launcher, with no root: `curl -LsSf https://astral.sh/uv/install.sh"
               " | sh` (uv; setup then makes its own Python)";
    if (program == "claude") return "Claude Code: `curl -fsSL https://claude.ai/install.sh | bash`";
    if (program == "codex")
        return "Codex: install it from its vendor, OpenAI, as its native program, not the npm package that runs on Node "
               "(or pass --binary PATH)";
    if (program == "systemctl")
        return "a systemd user manager (`systemctl --user`); without one, run setup with --no-login-item";
    return program + " (or pass --binary PATH)";
}

// The Python version of `python` as major*100+minor, or 0.
int pythonVersion(Ports& ports, const std::string& python) {
    const Run v = ports.run({python, "-c", "import sys; print(sys.version_info[0]*100+sys.version_info[1])"}, "/", true);
    if (v.code != 0) return 0;
    return std::atoi(v.out.c_str());
}

} // namespace

std::string claudeRefusal(const Run& r, const std::string& path, std::string* version) {
    const std::string reinstall = "install Claude Code: `curl -fsSL https://claude.ai/install.sh | bash`";
    if (r.code != 0)
        return "a Claude Code that runs: `" + path + " --version` " +
               (r.code < 0 ? std::string("did not run") : "exited " + std::to_string(r.code)) + "; " + reinstall;
    // "2.1.322 (Claude Code)": major.minor.patch at the start of its output.
    std::size_t at = r.out.find_first_not_of(" \t\r\n");
    int parts[3] = {0, 0, 0};
    for (int i = 0; i < 3; ++i) {
        if (at == std::string::npos || at >= r.out.size() || !std::isdigit(static_cast<unsigned char>(r.out[at])))
            return "a Claude Code setup can read: `" + path + " --version` printed no version; " + reinstall;
        std::size_t end = at;
        while (end < r.out.size() && std::isdigit(static_cast<unsigned char>(r.out[end])) && end - at < 9) ++end;
        parts[i] = std::atoi(r.out.substr(at, end - at).c_str());
        at = end;
        if (i < 2) {
            if (at >= r.out.size() || r.out[at] != '.')
                return "a Claude Code setup can read: `" + path + " --version` printed no version; " + reinstall;
            ++at;
        }
    }
    if (at < r.out.size() && (r.out[at] == '.' || std::isdigit(static_cast<unsigned char>(r.out[at]))))
        return "a Claude Code setup can read: `" + path + " --version` printed no version; " + reinstall;
    const std::string found = std::to_string(parts[0]) + "." + std::to_string(parts[1]) + "." + std::to_string(parts[2]);
    int want[3] = {0, 0, 0};
    std::sscanf(kMeasuredClaude, "%d.%d.%d", &want[0], &want[1], &want[2]);
    for (int i = 0; i < 3; ++i) {
        if (parts[i] > want[i]) break;
        if (parts[i] < want[i])
            return std::string("Claude Code ") + kMeasuredClaude + " or newer, the version nexus measured its walls on (" +
                   path + " is " + found + "): `" + path + " update`";
    }
    *version = found;
    return "";
}

std::string recordText(const Record& r) {
    return "nexus-setup 1\nbuild " + r.build + "\nharness " + r.harness + "\naccount " + r.account + "\nworkspace " +
           r.workspace + "\nend\n";
}

bool readRecord(const std::string& text, Record* out) {
    std::istringstream in(text);
    std::string line;
    if (!std::getline(in, line) || line != "nexus-setup 1") return false;
    Record r;
    bool ended = false;
    while (std::getline(in, line)) {
        if (line == "end") {
            ended = true;
            break;
        }
        const auto space = line.find(' ');
        if (space == std::string::npos) return false;
        const std::string key = line.substr(0, space), value = line.substr(space + 1);
        if (key == "build") r.build = value;
        else if (key == "harness") r.harness = value;
        else if (key == "account") r.account = value;
        else if (key == "workspace") r.workspace = value;
    }
    if (!ended || r.build.empty() || r.harness.empty() || r.account.empty() || r.workspace.empty()) return false;
    *out = r;
    return true;
}

std::string driversText(const Options& o, const std::string& workspace, const DriverPaths& p) {
    std::string out = "# Made by `nexus server setup` (docs/setup.md): the installing harness as the primary conversation,\n"
                      "# on the account " + o.account + ", in " + workspace + ". docs/accounts.md says how to add AIs.\n";
    out += "primary " + o.harness + " " + o.account + " " + workspace + "\n";
    if (!o.name.empty()) out += "primary-name " + o.name + "\n";
    // The installing AI is admin unless the person chose sandboxed (docs/setup.md, "Admin or sandboxed").
    if (!o.sandboxed) out += "primary-admin\n";
    if (o.harness == accounts::kMockHarness) {
        // The Mock provider (docs/mock.md, "The Mock provider"): its driver and its sign-in are verbs of
        // the placed program itself, with no launcher, harness or Python. Its replies name the AI they speak as.
        const std::string shown = !o.name.empty() ? o.name : std::string(accounts::productName(o.harness));
        out += "primary-driver mock " + jsonArray({p.binary, "mock-driver", "--ai", shown}) + "\n";
        if (!hasSpace(p.binary))
            out += "driver mock " + p.binary + " mock-driver --ai {ai} --account " + o.account + "\n";
        std::vector<std::string> signin = {p.binary, "mock-signin"};
        if (o.autoSignIn) signin.push_back("--auto");
        out += "signin mock " + jsonArray(signin) + "\n";
        return out;
    }
    const std::vector<std::string> launcher = {p.python, "-I", "-m", "nexus_policy", "primary-driver", o.harness};
    std::vector<std::string> driver;
    if (o.harness == "claude") {
        driver = {p.node, p.claudeMain, "--claude", p.binary};
    } else {
        driver = {p.python, "-I", "-m", "nexus_rpc.driver", o.harness, "--binary", p.binary};
    }
    std::vector<std::string> primary = launcher;
    primary.insert(primary.end(), driver.begin(), driver.end());
    out += "primary-driver " + o.harness + " " + jsonArray(primary) + "\n";
    // The harness's own driver line, for AIs added later on its accounts (docs/accounts.md "Adding an AI"): words
    // split at spaces, so it is left out when a path holds one.
    std::string line = "driver " + o.harness;
    bool spaced = false;
    for (const std::string& w : driver) {
        spaced = spaced || hasSpace(w);
        line += " " + w;
    }
    if (!spaced) out += line + " --account " + o.account + "\n";
    if (o.harness != "claude") {
        out += "signin " + o.harness + " " +
               jsonArray({p.python, "-I", "-m", "nexus_rpc.enroll", o.harness, "--binary", p.binary}) + "\n";
    }
    return out;
}

bool fetchesHarness(const std::string& harness) {
    return harness == "grok" || harness == "antigravity" || harness == "muse";
}

std::vector<std::vector<std::string>> pythonSteps(const std::string& uv, const std::string& python3,
                                                  const std::string& venv, const std::string& venvPython,
                                                  bool haveVenv, const std::string& source) {
    const std::string lock = source + "/policy/requirements.lock";
    std::vector<std::vector<std::string>> steps;
    std::vector<std::string> install;
    if (!uv.empty()) {
        // Copies, and no cache that outlives the step: with uv's Linux default (hard links into its cache) a write to
        // the live venv is a write to the cache entry, and a later venv built from that cache comes out the same.
        if (!haveVenv)
            steps.push_back({uv, "venv", "--link-mode", "copy", "--no-cache", "--prompt", kVenvName, "--python", "3.12",
                             venv});
        install = {uv, "pip", "install", "--link-mode", "copy", "--no-cache", "--python", venvPython};
    } else {
        if (!haveVenv) steps.push_back({python3, "-m", "venv", "--prompt", kVenvName, venv});
        install = {venvPython, "-m", "pip", "install", "--quiet"};
    }
    std::vector<std::string> pinned = install;
    pinned.insert(pinned.end(), {"--require-hashes", "--only-binary", ":all:", "-r", lock});
    steps.push_back(pinned);
    std::vector<std::string> own = install;
    own.insert(own.end(), {"--no-build-isolation", "--no-deps", source + "/policy", source + "/drivers/rpc"});
    steps.push_back(own);
    // Its files against their RECORD with nothing of the venv run (-S: no site, so no .pth), then what nexus imports.
    steps.push_back({venvPython, "-I", "-S", "-c", venvRecordScript()});
    steps.push_back({venvPython, "-I", "-c", venvCheckScript()});
    return steps;
}

std::string venvRecordScript() {
    // With -S, site never runs, and it is site that makes sys.prefix the venv: so the venv is found from the
    // interpreter as invoked (<venv>/bin/python) and its pyvenv.cfg, and its site-packages from the venv scheme.
    // Every file under site-packages must be vouched for (review la3: a dropped .pth passed, then ran at import):
    //  - named in a RECORD with a hash, and matching it;
    //  - or a distribution's own RECORD (it cannot hash itself);
    //  - or a pyc in __pycache__ of a source named in a RECORD with a hash, tagged for this interpreter, or one a
    //    RECORD names without a hash (pip's): what Python writes on import or install. Python loads such a pyc on its
    //    header alone (the source's mtime and size), never its code, so none is trusted: each is removed, and the
    //    first import compiles from the source just checked.
    // Anything else (a .pth, .py, sitecustomize, .so, a sourceless or unmatched pyc, another unhashed entry, a
    // symlinked directory) is refused. Nothing is removed unless all of it passes.
    return "import base64, hashlib, importlib.metadata as md, os, re, sys, sysconfig\n"
           "venv = os.path.dirname(os.path.dirname(os.path.abspath(sys.executable)))\n"
           "prefix = os.path.realpath(venv) + os.sep\n"
           "bad = []\n"
           "if not os.path.isfile(os.path.join(venv, 'pyvenv.cfg')):\n"
           "    bad.append('not a venv: %s' % venv)\n"
           "paths = sysconfig.get_paths(scheme='venv', vars={'base': venv, 'platbase': venv})\n"
           "where = sorted({paths['purelib'], paths['platlib']})\n"
           "if not all(os.path.realpath(w).startswith(prefix) for w in where):\n"
           "    bad.append('site-packages is outside the venv: %s' % where)\n"
           "pyc = re.compile(r'^([A-Za-z_][A-Za-z0-9_]*)\\.' + re.escape(sys.implementation.cache_tag) +\n"
           "                 r'(\\.opt-[12])?\\.pyc$')\n"
           "hashed, unhashed, stale = set(), set(), []\n"
           "seen = 0\n"
           "for d in md.distributions(path=where):\n"
           "    seen += 1\n"
           "    for f in d.files or ():\n"
           "        p = os.path.normpath(str(d.locate_file(f)))\n"
           "        if not f.hash:\n"
           "            unhashed.add(p)\n"
           "            continue\n"
           "        hashed.add(p)\n"
           "        try:\n"
           "            data = open(p, 'rb').read()\n"
           "        except OSError as e:\n"
           "            bad.append('%s: %s' % (p, e))\n"
           "            continue\n"
           "        got = base64.urlsafe_b64encode(hashlib.new(f.hash.mode, data).digest()).rstrip(b'=').decode()\n"
           "        if got != f.hash.value:\n"
           "            bad.append('%s does not match its RECORD' % p)\n"
           "if not seen:\n"
           "    bad.append('no installed distribution in %s' % where)\n"
           "for sp in where:\n"
           "    for root, dirs, files in os.walk(sp):\n"
           "        for n in dirs:\n"
           "            if os.path.islink(os.path.join(root, n)):\n"
           "                bad.append('%s is a symlinked directory, which no install makes' % os.path.join(root, n))\n"
           "        for n in files:\n"
           "            p = os.path.normpath(os.path.join(root, n))\n"
           "            if p in hashed:\n"
           "                continue\n"
           "            if os.path.basename(root) == '__pycache__' and n.endswith('.pyc'):\n"
           "                m = pyc.match(n)\n"
           "                source = m and os.path.normpath(os.path.join(os.path.dirname(root), m.group(1) + '.py'))\n"
           "                if p in unhashed or source in hashed:\n"
           "                    stale.append(p)\n"
           "                    continue\n"
           "            if p in unhashed and n == 'RECORD' and os.path.basename(root).endswith('.dist-info'):\n"
           "                continue\n"
           "            if p in unhashed:\n"
           "                bad.append('%s has no hash in its RECORD' % p)\n"
           "            else:\n"
           "                bad.append('%s is not named in any RECORD' % p)\n"
           "for line in bad:\n"
           "    print('venv check: ' + line, file=sys.stderr)\n"
           "if not bad:\n"
           "    for p in stale:\n"
           "        os.remove(p)\n"
           "sys.exit(1 if bad else 0)\n";
}

std::string venvCheckScript() {
    std::string modules;
    for (const char* m : kVenvModules) modules += std::string(modules.empty() ? "" : ", ") + "'" + m + "'";
    return "import importlib, os, sys\n"
           "prefix = os.path.realpath(sys.prefix) + os.sep\n"
           "bad = []\n"
           "for name in (" + modules + "):\n"
           "    try:\n"
           "        where = os.path.realpath(importlib.import_module(name).__file__)\n"
           "    except Exception as e:\n"
           "        bad.append('cannot import %s: %s' % (name, e))\n"
           "        continue\n"
           "    if not where.startswith(prefix):\n"
           "        bad.append('%s is outside the venv: %s' % (name, where))\n"
           "for line in bad:\n"
           "    print('venv check: ' + line, file=sys.stderr)\n"
           "sys.exit(1 if bad else 0)\n";
}

std::string lockHash(const std::string& source) {
    std::string text;
    if (!readFile(source + "/policy/requirements.lock", &text)) return "";
    return sha256Hex(text);
}

bool venvMatchesLock(const std::string& venv, const std::string& hash) {
    std::string had;
    if (hash.empty() || !readFile(venv + "/" + kVenvLockMarker, &had)) return false;
    while (!had.empty() && (had.back() == '\n' || had.back() == '\r' || had.back() == ' ')) had.pop_back();
    return had == hash;
}

namespace {

// Swaps the two paths in one step, where the system can: Linux renameat2 RENAME_EXCHANGE, macOS renamex_np RENAME_SWAP.
bool exchangePaths(const std::string& a, const std::string& b) {
#if defined(__linux__) && defined(SYS_renameat2)
    constexpr unsigned kExchange = 1u << 1;   // RENAME_EXCHANGE (linux/fs.h)
    return ::syscall(SYS_renameat2, AT_FDCWD, a.c_str(), AT_FDCWD, b.c_str(), kExchange) == 0;
#elif defined(__APPLE__)
    return ::renamex_np(a.c_str(), b.c_str(), RENAME_SWAP) == 0;
#else
    (void)a;
    (void)b;
    errno = ENOSYS;
    return false;
#endif
}

} // namespace

bool rewriteVenvPaths(const std::string& fresh, const std::string& live, std::string* why) {
    std::vector<std::string> files = {fresh + "/pyvenv.cfg"};
    std::error_code ec;
    for (fs::directory_iterator it(fresh + "/bin", ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code sec;
        if (it->is_symlink(sec) || !it->is_regular_file(sec)) continue;
        files.push_back(it->path().string());
    }
    for (const std::string& file : files) {
        std::string text;
        if (!readFile(file, &text) || text.find(fresh) == std::string::npos) continue;
        if (text.find('\0') != std::string::npos) continue;   // a binary: no path of ours in a text line to mend
        std::string mended;
        std::size_t from = 0;
        for (std::size_t at = text.find(fresh); at != std::string::npos; at = text.find(fresh, from)) {
            mended.append(text, from, at - from);
            mended += live;
            from = at + fresh.size();
        }
        mended.append(text, from, std::string::npos);
        struct stat st {};
        const mode_t mode = ::stat(file.c_str(), &st) == 0 ? (st.st_mode & 07777) : 0644;
        if (!writeFile(file, mended, mode, why)) return false;
    }
    return true;
}

bool replaceDir(const std::string& fresh, const std::string& live, std::string* why, bool exchange) {
    std::error_code ec;
    if (!fs::exists(fs::symlink_status(live, ec))) {
        if (::rename(fresh.c_str(), live.c_str()) == 0) return true;
        *why = "cannot rename " + fresh + " to " + live + ": " + std::strerror(errno);
        return false;
    }
    if (exchange && exchangePaths(fresh, live)) {
        fs::remove_all(fresh, ec);   // now the old one
        return true;
    }
    // No exchange here (a file system without it): the old one aside as .old, the fresh one in, the old one gone;
    // put back if the fresh one cannot go in.
    const std::string old = live + kVenvOldSuffix;
    fs::remove_all(old, ec);
    if (::rename(live.c_str(), old.c_str()) != 0) {
        *why = "cannot rename " + live + " to " + old + ": " + std::strerror(errno);
        return false;
    }
    if (::rename(fresh.c_str(), live.c_str()) != 0) {
        *why = "cannot rename " + fresh + " to " + live + ": " + std::strerror(errno);
        (void)::rename(old.c_str(), live.c_str());
        return false;
    }
    fs::remove_all(old, ec);
    return true;
}

std::vector<std::string> fetchCommand(const std::string& python, const std::string& harness, const std::string& dir) {
    return {python, "-I", "-m", "nexus_rpc.harness_fetch", harness, dir + "/harness-binaries"};
}

std::string tabLine(const Options& o) {
    if (!o.name.empty()) return "tab: " + o.name;
    const std::string_view product = accounts::productName(o.harness);
    return "tab: " + (product.empty() ? o.harness : std::string(product)) + " (no name given)";
}

unsigned testJobs(long online, long allowed) {
    const long n = allowed > 0 && (online <= 0 || allowed < online) ? allowed : online;
    return n > 0 ? static_cast<unsigned>(n) : 4;
}

std::size_t testsPassed(const std::string& output, std::string* why) {
    // ctest's summary: "100% tests passed, 0 tests failed out of 276" or "100% tests passed out of 276".
    const std::string mark = "100% tests passed";
    const auto at = output.rfind(mark);
    if (at == std::string::npos) {
        *why = "ctest did not report every test passed";
        return 0;
    }
    const auto of = output.find("out of ", at);
    if (of == std::string::npos) {
        *why = "ctest's summary names no count";
        return 0;
    }
    const std::size_t n = std::strtoul(output.c_str() + of + 7, nullptr, 10);
    if (n == 0) *why = "ctest ran no test";
    return n;
}

namespace {

// A value inside a quoted systemd word: the specifier sign and the two characters a quoted word escapes.
std::string unitQuoted(const std::string& text) {
    std::string out;
    for (const char c : text) {
        if (c == '\r' || c == '\n') out += ' ';
        else if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else if (c == '%') out += "%%";
        else out += c;
    }
    return out;
}

// GNOME's settings for the hotkey (the `hotkey` step): its list of custom shortcuts, ours in it, and the window
// manager's own use of the same key.
const char* const kGnomeKeysSchema = "org.gnome.settings-daemon.plugins.media-keys";
const char* const kGnomeKeyPath = "/org/gnome/settings-daemon/plugins/media-keys/custom-keybindings/nexus/";
const char* const kGnomeWmSchema = "org.gnome.desktop.wm.keybindings";
const char* const kGnomeBinding = "<Alt>grave";

// `text` in lower case (ASCII), as a desktop's name is compared.
std::string lowered(std::string text) {
    for (char& c : text)
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    return text;
}

// The person's step for the hotkey on a desktop setup does not bind itself (every one but GNOME), by its
// XDG_CURRENT_DESKTOP, lowered: the one line or the one place to add Alt-` running `toggle`. Pure.
std::string hotkeyStep(const std::string& desktop, const std::string& toggle) {
    const auto is = [&](const char* name) { return desktop.find(name) != std::string::npos; };
    // sway reads ~/.config/sway/config in place of its own /etc/sway/config, not as well: with no such file, the one
    // line made into one would be all of sway's config (no keys, no bar), so the step copies sway's own first.
    if (is("sway"))
        return "add `bindsym Mod1+grave exec " + toggle + "` to ~/.config/sway/config, then `swaymsg reload` (with no "
               "such file yet, first `mkdir -p ~/.config/sway && cp /etc/sway/config ~/.config/sway/config`: sway reads "
               "yours in place of its own)";
    if (is("hyprland"))
        return "add `bind = ALT, grave, exec, " + toggle + "` to ~/.config/hypr/hyprland.conf (Hyprland reloads it)";
    if (is("kde"))
        return "KWin's shortcut service did not answer, so nothing was bound: run setup again from a terminal in the "
               "Plasma session (it binds Alt-` there), or in System Settings, Keyboard, Shortcuts, take Alt-` from "
               "KWin's \"Walk Through Windows of Current Application\", then Add New, Command or Script: `" + toggle +
               "`, and give it Alt-` (the key left of 1)";
    if (is("river"))
        return "add `riverctl map normal Alt grave spawn '" + toggle + "'` to ~/.config/river/init";
    if (is("labwc"))
        return "add `<keybind key=\"A-grave\"><action name=\"Execute\" command=\"" + toggle +
               "\"/></keybind>` to the <keyboard> of ~/.config/labwc/rc.xml, then `labwc --reconfigure`";
    return "bind Alt-` (the key left of 1) in your desktop's keyboard shortcuts to the command `" + toggle +
           "` (sway: `bindsym Mod1+grave exec " + toggle + "`; setup binds it on GNOME, not on this desktop)";
}

// A gsettings string value: single-quoted, as GVariant's text form.
std::string gvariantString(const std::string& text) {
    std::string out = "'";
    for (const char c : text) {
        if (c == '\'' || c == '\\') out += '\\';
        out += c;
    }
    return out + "'";
}

std::string trimmed(std::string text) {
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) text.pop_back();
    return text;
}

// A gsettings list of strings (`['a', 'b']`, or `@as []`) without `item`, or with it added, in GVariant's text form.
// `changed` says whether the list differs from the one read. Items hold no quote or comma here (key names and dconf
// paths), so the text is split on its quotes.
std::string gvariantList(const std::string& had, const std::string& item, bool add, bool* changed) {
    std::vector<std::string> items;
    for (std::size_t at = had.find('\''); at != std::string::npos;) {
        const std::size_t end = had.find('\'', at + 1);
        if (end == std::string::npos) break;
        items.push_back(had.substr(at + 1, end - at - 1));
        at = had.find('\'', end + 1);
    }
    const auto found = std::find(items.begin(), items.end(), item);
    *changed = add ? found == items.end() : found != items.end();
    if (add && found == items.end()) items.push_back(item);
    if (!add && found != items.end()) items.erase(found);
    if (items.empty()) return "@as []";
    std::string out = "[";
    for (std::size_t i = 0; i < items.size(); ++i) out += (i ? ", '" : "'") + items[i] + "'";
    return out + "]";
}

// KDE's shortcut service (kdeHotkey): kglobalaccel's D-Bus interface, the KWin pair setup takes its keys from, and
// Nexus's own shortcut. A key sequence is up to four Qt key codes (QKeySequence on the bus, `ai`); Alt-` is
// Qt::ALT | Qt::Key_QuoteLeft and Alt-~ Qt::ALT | Qt::Key_AsciiTilde, as KWin's tabbox names them.
const char* const kKdeWalk = "Walk Through Windows of Current Application";
const char* const kKdeWalkReverse = "Walk Through Windows of Current Application (Reverse)";
const char* const kKdeSignature = "asa(ai)";
constexpr long long kKdeAlt = 0x08000000;
constexpr long long kKdeAltGrave = kKdeAlt | 0x60;
constexpr long long kKdeAltTilde = kKdeAlt | 0x7e;
// kglobalaccel's setShortcutKeys flags: SetPresent (the shortcut is live now, as a running program's is) and
// NoAutoloading (the keys given, not ones kept from before).
constexpr int kKdeSetPresentNoAutoloading = 2 | 4;

using KeySequences = std::vector<std::vector<long long>>;

std::vector<std::string> kdeWalkId(const char* action) { return {"kwin", action, "KWin", action}; }
std::vector<std::string> kdeNexusId() { return {kKdeDesktopFile, "_launch", "Nexus", "Show or hide nexus"}; }

// `busctl --user call` of kglobalaccel's `method` with these words after the signature.
std::vector<std::string> kdeCall(const std::string& busctl, const char* method, const std::string& signature,
                                 const std::vector<std::string>& words) {
    std::vector<std::string> argv = {busctl, "--user", "call", "org.kde.kglobalaccel", "/kglobalaccel",
                                     "org.kde.KGlobalAccel", method, signature};
    argv.insert(argv.end(), words.begin(), words.end());
    return argv;
}

// An action id (`as`): its count, then its words.
std::vector<std::string> kdeIdWords(const std::vector<std::string>& id) {
    std::vector<std::string> words = {std::to_string(id.size())};
    words.insert(words.end(), id.begin(), id.end());
    return words;
}

// Key sequences (`a(ai)`) as busctl's words: their count, then each one's length and codes.
std::vector<std::string> kdeKeyWords(const KeySequences& keys) {
    std::vector<std::string> words = {std::to_string(keys.size())};
    for (const auto& sequence : keys) {
        words.push_back(std::to_string(sequence.size()));
        for (const long long code : sequence) words.push_back(std::to_string(code));
    }
    return words;
}

// busctl's answer `a(ai) 2 4 268435552 0 0 0 4 134217824 0 0 0` as its key sequences. False when it is not one.
bool kdeParseKeys(const std::string& out, KeySequences* keys) {
    std::istringstream in(out);
    std::string type;
    long long count = -1;
    if (!(in >> type >> count) || type != "a(ai)" || count < 0) return false;
    keys->clear();
    for (long long i = 0; i < count; ++i) {
        long long length = -1;
        if (!(in >> length) || length < 0) return false;
        std::vector<long long> sequence;
        for (long long j = 0; j < length; ++j) {
            long long code = 0;
            if (!(in >> code)) return false;
            sequence.push_back(code);
        }
        keys->push_back(sequence);
    }
    return true;
}

// Whether `sequence` is the one key `code` (kglobalaccel pads a sequence with zeros to four).
bool kdeIsKey(const std::vector<long long>& sequence, long long code) {
    if (sequence.empty() || sequence[0] != code) return false;
    return std::all_of(sequence.begin() + 1, sequence.end(), [](long long c) { return c == 0; });
}

KeySequences kdeWithout(const KeySequences& keys, long long code) {
    KeySequences left;
    for (const auto& sequence : keys)
        if (!kdeIsKey(sequence, code)) left.push_back(sequence);
    return left;
}

// A word for a shell line: as it is when it holds nothing a shell reads, else in single quotes.
std::string shellWord(const std::string& word) {
    const bool plain = !word.empty() && std::all_of(word.begin(), word.end(), [](unsigned char c) {
        return std::isalnum(c) || c == '/' || c == '.' || c == '_' || c == '-' || c == ':' || c == '=' || c == '+' ||
               c == ',' || c == '@';
    });
    if (plain) return word;
    std::string out = "'";
    for (const char c : word) {
        if (c == '\'') out += "'\\''";
        else out += c;
    }
    return out + "'";
}

std::string shellLine(const std::vector<std::string>& argv) {
    std::string out;
    for (const std::string& word : argv) out += (out.empty() ? "" : " ") + shellWord(word);
    return out;
}

} // namespace

std::string kdeDesktopEntry(const std::string& toggle) {
    // Exec: each word quoted where it must be (a space, or a reserved character), with ", `, $ and \ escaped inside
    // the quotes, and % doubled, as the Desktop Entry Specification says; toggle is "<program> --toggle".
    std::string exec;
    const std::string flag = " --toggle";
    const bool hasFlag = toggle.size() > flag.size() && toggle.compare(toggle.size() - flag.size(), flag.size(), flag) == 0;
    const std::string program = hasFlag ? toggle.substr(0, toggle.size() - flag.size()) : toggle;
    const bool quote = std::any_of(program.begin(), program.end(), [](char c) {
        return c == ' ' || c == '\t' || c == '"' || c == '\'' || c == '\\' || c == '>' || c == '<' || c == '~' ||
               c == '|' || c == '&' || c == ';' || c == '$' || c == '*' || c == '?' || c == '#' || c == '(' ||
               c == ')' || c == '`';
    });
    if (quote) exec += '"';
    for (const char c : program) {
        if (c == '%') exec += "%%";
        else if (quote && c == '\\') exec += "\\\\\\\\";
        else if (quote && (c == '"' || c == '`' || c == '$')) exec += std::string("\\\\") + c;
        else exec += c;
    }
    if (quote) exec += '"';
    if (hasFlag) exec += flag;
    std::string out;
    out += "[Desktop Entry]\n";
    out += "Type=Application\n";
    out += "Name=nexus\n";
    out += "Comment=Show or hide nexus (Alt-`, bound by nexus server setup)\n";
    out += "Exec=" + exec + "\n";
    out += "NoDisplay=true\n";
    // `nexus --toggle` opens no window of its own: without this, each press shows Plasma's launch feedback (a busy
    // cursor and a task-bar entry) until it times out.
    out += "StartupNotify=false\n";
    return out;
}

KdeHotkey kdeHotkey(const std::string& busctl, const std::string& home, const std::string& toggle,
                    const std::function<Run(const std::vector<std::string>& argv)>& run) {
    KdeHotkey k;
    const auto read = [&](const std::vector<std::string>& id, KeySequences* keys) {
        const Run r = run(kdeCall(busctl, "shortcutKeys", "as", kdeIdWords(id)));
        return r.code == 0 && kdeParseKeys(trimmed(r.out), keys);
    };
    KeySequences walk, reverse, ours;
    if (busctl.empty() || !read(kdeWalkId(kKdeWalk), &walk) || !read(kdeWalkId(kKdeWalkReverse), &reverse) ||
        !read(kdeNexusId(), &ours))
        return k;
    k.reached = true;

    const std::string file = home + "/.local/share/applications/" + kKdeDesktopFile;
    const std::string entry = kdeDesktopEntry(toggle);
    const KeySequences wanted = {{kKdeAltGrave, 0, 0, 0}};
    const KeySequences walkLeft = kdeWithout(walk, kKdeAltGrave);
    const KeySequences reverseLeft = kdeWithout(reverse, kKdeAltTilde);
    std::string had;
    const bool fileSame = readFile(file, &had) && had == entry;
    const bool oursSame = ours.size() == 1 && kdeIsKey(ours[0], kKdeAltGrave);

    std::vector<std::vector<std::string>> undo;   // the undo's commands, in the order they run
    bool removeFile = false;                      // the undo ends by removing the desktop entry
    const auto finish = [&] {
        if (removeFile) undo.push_back({"rm", "-f", file});
        std::string line;
        for (const auto& argv : undo) line += (line.empty() ? "" : " && ") + shellLine(argv);
        k.undo = line;
        return k;
    };
    const auto set = [&](const char* method, const std::string& signature, std::vector<std::string> words) {
        const Run r = run(kdeCall(busctl, method, signature, words));
        if (r.code != 0) k.fail = std::string("kglobalaccel refused ") + method + " (busctl exited " +
                                  std::to_string(r.code) + ":" + lastLines(r.out, 3) + ")";
        return r;
    };
    const auto join = [](std::vector<std::string> a, const std::vector<std::string>& b) {
        a.insert(a.end(), b.begin(), b.end());
        return a;
    };

    // KWin's pair first: kglobalaccel gives a key to one shortcut only.
    if (walkLeft.size() != walk.size() || reverseLeft.size() != reverse.size()) {
        for (const auto& [action, left, before] : {std::tuple{kKdeWalk, walkLeft, walk},
                                                   std::tuple{kKdeWalkReverse, reverseLeft, reverse}}) {
            if (left.size() == before.size()) continue;
            if (set("setForeignShortcutKeys", kKdeSignature, join(kdeIdWords(kdeWalkId(action)), kdeKeyWords(left)))
                    .code != 0)
                return finish();
            undo.push_back(kdeCall(busctl, "setForeignShortcutKeys", kKdeSignature,
                                   join(kdeIdWords(kdeWalkId(action)), kdeKeyWords(before))));
        }
        std::string taken;
        if (walkLeft.size() != walk.size()) taken = "Alt-` from KWin's \"" + std::string(kKdeWalk) + "\"";
        if (reverseLeft.size() != reverse.size())
            taken += (taken.empty() ? "" : " and ") + std::string("Alt-~ from \"") + kKdeWalkReverse + "\"";
        k.did.push_back("took " + taken + "; their other keys stay (Meta-` and Meta-~ by default)");
    }
    if (!fileSame) {
        std::string why;
        if (!writeFile(file, entry, 0644, &why)) {
            k.fail = why;
            return finish();
        }
        removeFile = true;
        k.did.push_back("wrote " + file + ", which runs `" + toggle + "`");
    }
    if (!oursSame || !fileSame) {
        if (set("doRegister", "as", kdeIdWords(kdeNexusId())).code != 0) return finish();
        const Run r = set("setShortcutKeys", std::string(kKdeSignature) + "u",
                          join(join(kdeIdWords(kdeNexusId()), kdeKeyWords(wanted)),
                               {std::to_string(kKdeSetPresentNoAutoloading)}));
        if (r.code != 0) return finish();
        undo.insert(undo.begin(), kdeCall(busctl, "unRegister", "as", kdeIdWords(kdeNexusId())));
        removeFile = true;
        KeySequences got;
        if (!kdeParseKeys(trimmed(r.out), &got) || got != wanted) {
            k.fail = "kglobalaccel did not give Alt-` to nexus (it answered " + trimmed(r.out) + "): another " +
                     "shortcut may hold it, in System Settings, Keyboard, Shortcuts";
            return finish();
        }
        k.did.push_back("bound Alt-` in KDE to `" + toggle + "` (System Settings, Keyboard, Shortcuts: nexus)");
    }
    return finish();
}

std::string windowUnit(const std::string& program, const std::string& home, const std::string& path) {
    std::string out;
    out += "[Unit]\n";
    out += "Description=nexus window (hidden until Alt-backtick)\n";
    out += "PartOf=graphical-session.target\n";
    out += "After=graphical-session.target\n";
    // Only in a Wayland session: with nobody logged in, or on X11, the unit is skipped rather than failed.
    out += "ConditionEnvironment=WAYLAND_DISPLAY\n\n";
    out += "[Service]\n";
    out += "Type=simple\n";
    if (!home.empty()) out += "Environment=\"HOME=" + unitQuoted(home) + "\"\n";
    if (!path.empty()) out += "Environment=\"PATH=" + unitQuoted(path) + "\"\n";
    out += "ExecStart=\"" + unitQuoted(program) + "\"\n";
    // Always: a window whose compositor dropped it ends with status 0 (Prax delivers a quit), and the person has no
    // other way to get it back. The session's end stops the unit (PartOf), which no restart follows.
    out += "Restart=always\n";
    out += "RestartSec=2\n\n";
    out += "[Install]\n";
    out += "WantedBy=graphical-session.target\n";
    return out;
}

// The source the build is made from, into the stage as `drivers/source/` (docs/house.md, docs/builds.md "The layout"): the
// checkout's tracked files as they are in it now, which are what was built, and NEXUS-SOURCE saying the commit, whether
// the checkout held changes not committed, Nexus's version and how many files. It is in the build's hash and read-only
// like the rest of it, so an AI reading it (nexus_source) reads what runs it. Empty, or why it was left out: a source
// that is not a git checkout gives a build without source, which runs the same.
namespace {
std::string stageSource(const Ports& ports, const std::string& source, const std::string& stage, std::size_t* count) {
    *count = 0;
    const Run list = ports.run({"git", "-C", source, "-c", "core.quotepath=off", "ls-files"}, source, true);
    const Run head = ports.run({"git", "-C", source, "rev-parse", "HEAD"}, source, true);
    if (list.code != 0 || head.code != 0 || head.out.size() < 40) return "git ls-files or rev-parse in " + source + " failed (not a git checkout?)";
    const Run status = ports.run({"git", "-C", source, "status", "--porcelain", "--untracked-files=no"}, source, true);
    std::error_code ec;
    std::istringstream lines(list.out);
    for (std::string path; std::getline(lines, path);) {
        if (path.empty() || path.front() == '"' || path.front() == '/' || path.find("..") != std::string::npos) continue;
        const fs::path from = fs::path(source) / path, to = fs::path(stage) / "drivers" / "source" / path;
        if (!fs::exists(fs::symlink_status(from, ec))) continue;   // tracked, removed in the checkout: not built
        fs::create_directories(to.parent_path(), ec);
        if (!ec) fs::copy(from, to, fs::copy_options::copy_symlinks, ec);
        if (ec) return "copying " + path + " into the stage failed: " + ec.message();
        ++*count;
    }
    std::string version, cmake;
    if (readFile(source + "/CMakeLists.txt", &cmake)) {
        const std::size_t at = cmake.find("project(nexus VERSION ");
        if (at != std::string::npos) {
            const std::size_t from = at + 22, end = cmake.find_first_of(" )", from);
            version = cmake.substr(from, end == std::string::npos ? std::string::npos : end - from);
        }
    }
    std::string commit = head.out.substr(0, head.out.find_first_of("\r\n"));
    std::string why;
    if (!writeFile(stage + "/drivers/source/NEXUS-SOURCE", "commit " + commit + "\nchanges " +
                   std::string(status.code == 0 && status.out.find_first_not_of(" \r\n") == std::string::npos ? "none" : "uncommitted") +
                   "\nversion " + version + "\nfiles " + std::to_string(*count) + "\n", 0644, &why))
        return why;
    return {};
}
} // namespace

bool buildTreeOf(const std::string& self, bool macos, std::string* build, std::string* source, std::string* why) {
    std::string dir;
    const std::string tail = kAppProgramTail;
    if (macos && self.size() > tail.size() && self.compare(self.size() - tail.size(), tail.size(), tail) == 0) {
        dir = self.substr(0, self.size() - tail.size());
    } else if (!macos && self.size() > 6 && self.compare(self.size() - 6, 6, "/nexus") == 0) {
        dir = self.substr(0, self.size() - 6);
    } else {
        *why = "this program (" + self + ") is not a build tree's: run setup from the build you made, "
               "`build/nexus-server setup` in the checkout";
        return false;
    }
    std::string cache;
    if (!readFile(dir + "/CMakeCache.txt", &cache)) {
        *why = dir + " has no CMakeCache.txt, so it is not a build tree (an installed build cannot set itself up): run "
               "setup from the build you made, `build/nexus-server setup` in the checkout";
        return false;
    }
    std::istringstream in(cache);
    for (std::string line; std::getline(in, line);) {
        const std::string key = "CMAKE_HOME_DIRECTORY:INTERNAL=";
        if (line.rfind(key, 0) == 0) *source = line.substr(key.size());
    }
    if (source->empty() || !exists(*source + "/CMakeLists.txt")) {
        *why = dir + "/CMakeCache.txt names no checkout with a CMakeLists.txt";
        return false;
    }
    *build = dir;
    return true;
}

bool confirmServing(Ports& ports, ServerSeen* last) {
    const std::uint64_t until = ports.nowMs() + ports.confirmMs;
    *last = ports.status();
    while (!(last->serving && !last->draining) && ports.nowMs() < until) {
        ports.sleepMs(200);
        *last = ports.status();
    }
    return last->serving && !last->draining;
}

int run(const Context& ctx, const Options& given, Ports& ports, Result& r) {
    r = Result{};
    Options o = given;
    Step s{ctx, o, ports, r};
    const std::string dir = trimSlash(ctx.serverDir);
    const std::string home = trimSlash(ctx.home);
    const bool defaultDir = dir == home + "/.nexus/server";

    // check: Windows needs WSL2 (wsl_version.h). Refused before anything else: no file, program or port is touched.
    if (ctx.wsl1) return s.fail(kExitRefused, wsl1Refusal(ctx.distro));

    // check: the options.
    if (std::find(kHarnesses.begin(), kHarnesses.end(), o.harness) == kHarnesses.end())
        return s.fail(kExitUsage, "unknown harness `" + o.harness + "`: claude, codex, antigravity, grok or muse");
    if (!accounts::isName(o.account))
        return s.fail(kExitUsage, "the account `" + o.account + "` is not a name: 1 to 64 letters, digits, '-', '_' "
                                  "or '.'");
    std::string workspace = o.workspace.empty() ? home + "/NexusWorkspaces/" + o.harness : o.workspace;
    if (workspace.rfind("~/", 0) == 0) workspace = home + workspace.substr(1);
    workspace = trimSlash(workspace);
    if (workspace.empty() || workspace.front() != '/')
        return s.fail(kExitUsage, "--workspace must be an absolute directory");
    if (workspace == home)
        return s.fail(kExitUsage, "--workspace is your home directory, where an AI kept to its directory cannot work: "
                                  "give it a folder of its own (the default is ~/NexusWorkspaces/" + o.harness + ")");

    // check: the server's socket fits a Unix socket's address, or the server cannot start there.
    if ((dir + "/server.sock").size() > sizeof(sockaddr_un{}.sun_path) - 1)
        return s.fail(kExitUsage, dir + "/server.sock is longer than a Unix socket's address holds (" +
                                      std::to_string(sizeof(sockaddr_un{}.sun_path) - 1) + " bytes): give a shorter "
                                      "--dir");

    // check (macOS): the login items load into this user's desktop (Aqua) session, gui/<uid>, and launchd takes them
    // only from a process inside it: over ssh, from su, or as a user with no desktop open, `launchctl bootstrap` fails
    // ("125: Domain does not support specified action"). `launchctl managername` names the session this process is in,
    // which is that very condition; `launchctl print gui/<uid>` would not do, as it answers over ssh too whenever the
    // person is logged in at the screen. Refused before anything is written; --no-login-item registers nothing.
    if (ctx.macos && o.loginItem) {
        const Run m = ports.run({"/bin/launchctl", "managername"}, "/", true);
        if (m.code != 0 || firstLine(m.out) != "Aqua")
            return s.fail(kExitRefused,
                "this is not your desktop session (launchctl managername says " +
                (m.code == 0 && !firstLine(m.out).empty() ? "\"" + firstLine(m.out) + "\"" : std::string("nothing")) +
                ", not \"Aqua\": over ssh, from su, or as a user not logged in at the screen), where the login items "
                "cannot load, so setup changes nothing. Either run setup from Terminal in the person's own desktop "
                "session on this Mac, or pass --no-login-item (the server is started from this session and does not "
                "come back after a restart) and open " + dir + "/current/Nexus.app yourself later");
    }
    // check (Linux): the login item is a systemd user unit, so a user manager must answer `systemctl --user`. In a
    // container, over `su`, or on a machine booted without systemd, systemctl is there and its user manager is not:
    // the cold run of 2026-12-04 found it only at the login item, after the tests and the placing, with a unit file
    // left behind. Refused before anything is written; --no-login-item registers nothing. (No systemctl at all is
    // named with the other missing programs below.)
    if (!ctx.macos && o.loginItem && !(ctx.wsl && !ctx.systemd)) {
        const std::string systemctl = ports.which("systemctl");
        if (!systemctl.empty()) {
            const Run m = ports.run({systemctl, "--user", "show-environment"}, "/", true);
            if (m.code != 0)
                return s.fail(kExitRefused,
                    "no systemd user manager answers here (`systemctl --user show-environment`: " +
                    (firstLine(m.out).empty() ? "exit " + std::to_string(m.code) : firstLine(m.out)) +
                    "), and the server's login item is a systemd user unit, so setup changes nothing. Either run "
                    "setup in your own login session (a desktop, or ssh as yourself, not su), or pass --no-login-item "
                    "(the server is started from this session and does not come back after a restart)");
        }
    }

    // check: a build tree.
    std::string build, source, why;
    if (!buildTreeOf(ctx.self, ctx.macos, &build, &source, &why)) return s.fail(kExitRefused, why);

    // check: no server setup did not make.
    Record record;
    std::string recordFile;
    const bool recorded = readFile(dir + "/" + kRecordName, &recordFile) && readRecord(recordFile, &record);
    const supervision::ServiceUnitPaths unit = supervision::serviceUnitPaths(dir, home, home + "/.nexus/server");
    const std::string unitFile = ctx.macos ? unit.launchdPlistPath : unit.systemdUnitPath;
    const std::string unitName = ctx.macos ? unit.launchdLabel : unit.systemdUnitName + ".service";
    const ServerSeen seen = ports.status();
    if (!recorded) {
        std::string there;
        if (exists(dir + "/builds/active") || exists(dir + "/" + builds::kStable)) there = "a build is placed there";
        else if (seen.serving) there = "a server is serving there";
        else if (exists(unitFile)) there = "its login item " + unitFile + " is there";
        if (!there.empty())
            return s.fail(kExitRefused, "a server is already set up in " + dir + " (" + there + "), so setup changes "
                "nothing: to put a newer build in place, use `nexus server install` (docs/builds.md \"Install\")");
    }
    // The server's own login item: none inside WSL with no systemd, where the window's relay starts the server.
    const bool serverItem = o.loginItem && !(ctx.wsl && !ctx.systemd);
    if (serverItem) {
        const std::string from = ports.loadedFrom(unitName);
        if (!from.empty() && from != unitFile)
            return s.fail(kExitRefused, "a login item named " + unitName + " is loaded from " + from + ", not " +
                          unitFile + ": that is another server's, and setup leaves it and changes nothing (run setup "
                          "as the user whose server it is, or with --no-login-item to start this one by hand)");
    }
    if (recorded) {
        if (record.harness != o.harness || record.account != o.account || record.workspace != workspace)
            s.note("already set up in " + dir + " for " + record.harness + " on the account " + record.account + " in " +
                   record.workspace + "; setup keeps that (to change the AI, see docs/accounts.md)");
        if (record.harness != o.harness) o.binary.clear();
        o.harness = record.harness;
        o.account = record.account;
        workspace = record.workspace;
    }

    // check: the programs it needs. Only those of the steps left to do.
    const bool placed = recorded && exists(dir + "/builds/" + record.build + "/manifest");
    std::vector<std::string> missing;
    std::string node, npm, ctest, uv, python3, binary;
    std::string cache;
    readFile(build + "/CMakeCache.txt", &cache);
    {
        std::istringstream in(cache);
        for (std::string line; std::getline(in, line);) {
            const std::string key = "CMAKE_CTEST_COMMAND:INTERNAL=";
            if (line.rfind(key, 0) == 0) ctest = line.substr(key.size());
        }
    }
    if (o.harness == "claude" || !placed) {
        node = ports.which("node");
        if (node.empty()) missing.push_back(installHint("node", ctx.macos));
    }
    if (!placed) {
        npm = ports.which("npm");
        if (npm.empty() && !node.empty()) missing.push_back(installHint("npm", ctx.macos));
        if (ctest.empty() || !executable(ctest)) ctest = ports.which("ctest");
        if (ctest.empty()) missing.push_back("ctest, which comes with cmake (" +
                                             std::string(ctx.macos ? "`brew install cmake`" : "your cmake") + ")");
    }
    const std::string venvPython = dir + "/" + kVenvName + "/bin/python";
    // Ready only when it was made from the lock the checkout holds now: a lock changed since (a version or hash
    // bumped) makes it again, as its marker (kVenvLockMarker) names another hash or none.
    const std::string venvLock = lockHash(source);
    const bool venvReady = executable(venvPython) && venvMatchesLock(dir + "/" + kVenvName, venvLock) &&
        ports.run({venvPython, "-I", "-c", "import nexus_policy, starlark, nexus_rpc"}, "/", true).code == 0;
    if (!venvReady) {
        uv = ports.which("uv");
        if (uv.empty() && exists(home + "/.local/bin/uv")) uv = home + "/.local/bin/uv";
        if (uv.empty()) {
            for (const char* name : {"python3.13", "python3.12", "python3.11", "python3"}) {
                const std::string p = ports.which(name);
                if (!p.empty() && pythonVersion(ports, p) >= 311 &&
                    ports.run({p, "-c", "import venv, ensurepip"}, "/", true).code == 0) {
                    python3 = p;
                    break;
                }
            }
            if (python3.empty()) missing.push_back(installHint("python", ctx.macos));
        }
    }
    if (o.harness == accounts::kMockHarness) {
        binary = dir + "/current/bin/nexus-server";   // the Mock is a verb of the program setup places: nothing to find
    } else if (o.harness == "claude") {
        binary = o.binary.empty() ? ports.which("claude") : o.binary;
        if (binary.empty()) missing.push_back(installHint("claude", ctx.macos));
    } else if (o.binary.empty() && fetchesHarness(o.harness)) {
        // nexus's own copy, fetched once the drivers' Python is there (below): nothing to find on the PATH.
    } else {
        binary = o.binary.empty() ? ports.which(harnessProgram(o.harness)) : o.binary;
        if (binary.empty()) missing.push_back(installHint(harnessProgram(o.harness), ctx.macos));
    }
    if (!binary.empty() && binary.front() != '/') return s.fail(kExitUsage, "--binary must be an absolute path");
    // The Claude driver runs this claude and no other (it installs none of its own): it must run, and be no older than
    // the Claude Code nexus measured its walls on, or the AI could not start.
    std::string claudeVersion;
    if (o.harness == "claude" && !binary.empty()) {
        const std::string refused = claudeRefusal(ports.run({binary, "--version"}, "/", true), binary, &claudeVersion);
        if (!refused.empty()) missing.push_back(refused);
    }
    if (serverItem && !ctx.macos && ports.which("systemctl").empty())
        missing.push_back(installHint("systemctl", ctx.macos));
    // window (WSL): the Windows build's nexus.exe, as WSL reaches it and as Windows names it.
    std::string windowHere, windowThere;
    if (ctx.wsl) {
        if (o.window.empty()) {
            missing.push_back("the window: build it on Windows (docs/windows.md, \"Build the window\"), then name its "
                              "program: --window 'C:\\src\\nexus\\build\\Release\\nexus.exe'");
        } else {
            windowHere = o.window;
            if (windowHere.front() != '/') {
                const Run u = ports.run({"wslpath", "-u", o.window}, "/", true);
                windowHere = u.code == 0 ? firstLine(u.out) : std::string();
            }
            if (windowHere.empty() || !exists(windowHere))
                return s.fail(kExitUsage, "--window " + o.window + ": no such file (the Windows build's "
                                          "build\\Release\\nexus.exe)");
            const Run w = ports.run({"wslpath", "-w", windowHere}, "/", true);
            windowThere = w.code == 0 ? firstLine(w.out) : std::string();
            if (windowThere.empty())
                return s.fail(kExitFailed, "wslpath -w " + windowHere + " gave no Windows path: " + lastLines(w.out, 3));
        }
    }
    if (!missing.empty()) {
        for (const std::string& m : missing) r.err.push_back("missing: " + m);
        r.err.push_back("install what is missing (none of it needs root), then run setup again");
        r.exit = kExitMissing;
        return r.exit;
    }

    std::string hash = recorded ? record.build : std::string();
    if (!placed) {
        // test: the build's own unit tests.
        const std::vector<std::string> test = {ctest, "--test-dir", build, "-L", "unit", "-j",
                                               std::to_string(ctx.cores), "--no-tests=error", "--output-on-failure"};
        std::size_t passed = 0;
        if (o.dryRun) {
            s.did("run the build's unit tests: ctest -L unit in " + build);
        } else {
            s.note("testing the build: ctest -L unit in " + build);
            const Run t = ports.run(test, build, true);
            passed = testsPassed(t.out, &why);
            if (t.code != 0 || passed == 0)
                return s.fail(kExitFailed, "the build's unit tests did not pass (" + (why.empty() ? std::string("ctest "
                    "exited ") + std::to_string(t.code) : why) + "), so it is not placed:" + lastLines(t.out, 20));
            s.did("tested the build: " + std::to_string(passed) + " unit tests passed");
        }

        // stage: the Claude driver, built in the checkout.
        const std::string driverSrc = source + "/drivers/claude";
        if (o.dryRun) {
            s.did("build the Claude driver: npm ci && npm run build in " + driverSrc);
        } else {
            for (const std::vector<std::string>& step :
                 {std::vector<std::string>{npm, "ci", "--no-audit", "--no-fund"},
                  std::vector<std::string>{npm, "run", "build"}}) {
                const Run b = ports.run(step, driverSrc, false);
                if (b.code != 0)
                    return s.fail(kExitFailed, "`npm " + step[1] + "` in " + driverSrc + " exited " +
                                               std::to_string(b.code) + " (its output is above)");
            }
            if (!exists(driverSrc + "/dist/src/main.js"))
                return s.fail(kExitFailed, "the Claude driver's build made no dist/src/main.js in " + driverSrc);
            s.did("built the Claude driver in " + driverSrc);
        }

        // stage: the tree.
        const std::string stage = dir + "/" + kStageName;
        if (o.dryRun) {
            s.did("stage the build in " + stage + " and place it with its evidence (builds place, builds current)");
        } else {
            std::error_code ec;
            fs::remove_all(stage, ec);
            fs::create_directories(stage + "/bin", ec);
            fs::create_directories(stage + "/drivers/claude", ec);
            if (ec) return s.fail(kExitFailed, "cannot make " + stage + ": " + ec.message());
            if (ctx.macos) {
                const Run d = ports.run({"/usr/bin/ditto", build + "/Nexus.app", stage + "/Nexus.app"}, "/", true);
                if (d.code != 0) return s.fail(kExitFailed, "ditto of " + build + "/Nexus.app failed:" + lastLines(d.out, 5));
                fs::create_symlink("../Nexus.app/Contents/MacOS/Nexus", stage + "/bin/nexus", ec);
            } else {
                fs::copy_file(build + "/nexus", stage + "/bin/nexus", ec);
                if (!ec) fs::create_symlink("nexus", stage + "/bin/nexus-link-relay", ec);
                if (!ec && exists(build + "/sandbox"))
                    fs::copy(build + "/sandbox", stage + "/bin/sandbox",
                             fs::copy_options::recursive | fs::copy_options::copy_symlinks, ec);
            }
            if (!ec) fs::create_symlink("nexus", stage + "/bin/nexus-server", ec);
            if (!ec) fs::create_symlink("nexus", stage + "/bin/nexus-signin-open", ec);
            for (const auto& [name, licence] : kHelpers) {
                if (ec) break;
                if (!exists(build + "/" + name)) continue;
                fs::copy_file(build + "/" + name, stage + "/bin/" + name, ec);
                if (!ec && !licence.empty() && exists(source + "/tools/" + licence + "/LICENSE"))
                    fs::copy_file(source + "/tools/" + licence + "/LICENSE", stage + "/bin/" + name + ".LICENSE", ec);
            }
            for (const char* part : {"package.json", "package-lock.json"}) {
                if (!ec) fs::copy_file(driverSrc + "/" + part, stage + "/drivers/claude/" + part, ec);
            }
            for (const char* part : {"dist", "bin"}) {
                if (!ec)
                    fs::copy(driverSrc + "/" + part, stage + "/drivers/claude/" + part,
                             fs::copy_options::recursive | fs::copy_options::copy_symlinks, ec);
            }
            if (ec) return s.fail(kExitFailed, "staging the build in " + stage + " failed: " + ec.message());
            // Production packages only, and not the Claude the Agent SDK bundles as an optional per-platform package (about
            // 300 MB): the driver runs the person's own claude, named by --claude (drivers/claude/src/claude.ts).
            const Run m = ports.run({npm, "ci", "--omit=dev", "--omit=optional", "--no-audit", "--no-fund"},
                                    stage + "/drivers/claude", false);
            if (m.code != 0)
                return s.fail(kExitFailed, "`npm ci --omit=dev --omit=optional` for the staged Claude driver exited " +
                                           std::to_string(m.code) + " (its output is above)");
            if (!writeFile(stage + "/formats", builds::thisBuildFormats(), 0644, &why)) return s.fail(kExitFailed, why);
            std::size_t sourceFiles = 0;
            const std::string leftOut = stageSource(ports, source, stage, &sourceFiles);
            if (leftOut.empty()) {
                s.did("staged the source it was built from: " + std::to_string(sourceFiles) + " files, for nexus_source");
            } else {
                fs::remove_all(stage + "/drivers/source", ec);
                s.note("the build holds no source, so its AIs cannot read the code that runs them (nexus_source): " + leftOut);
            }

            // place: the evidence names the staged tree's hash.
            const store::Status hashed = builds::hashTree(stage, &hash);
            if (!hashed.is_ok()) return s.fail(kExitFailed, "the staged build cannot be a build: " + hashed.message());
            const std::string evidence = stage + ".evidence";
            if (!writeFile(evidence, builds::evidenceText({hash, "pass", "nexus server setup: ctest -L unit, " +
                                     std::to_string(passed) + " tests, 0 failed"}), 0644, &why))
                return s.fail(kExitFailed, why);
            builds::Result placedResult;
            const int pc = builds::command(dir, {"place", stage, "--evidence", evidence}, {}, placedResult);
            if (pc != builds::kExitOk) {
                std::string text;
                for (const std::string& l : placedResult.err) text += "\n    " + l;
                return s.fail(kExitFailed, "builds place refused the staged build:" + text);
            }
            s.did("placed the build " + hash + " (tested)");
            fs::remove_all(stage, ec);
            fs::remove(evidence, ec);
            const Record made{hash, o.harness, o.account, workspace};
            if (!writeFile(dir + "/" + kRecordName, recordText(made), 0644, &why)) return s.fail(kExitFailed, why);
            record = made;
        }
    }

    // place: current.
    if (!o.dryRun) {
        builds::Result cur;
        std::error_code ec;
        const std::string target = fs::read_symlink(dir + "/builds/active", ec).string();
        if (ec || target.rfind("pair-" + hash + "-", 0) != 0) {
            const int cc = builds::command(dir, {"current", hash}, {}, cur);
            if (cc != builds::kExitOk) {
                std::string text;
                for (const std::string& l : cur.err) text += "\n    " + l;
                return s.fail(kExitFailed, "builds current " + hash + " failed:" + text);
            }
            s.did("made " + hash + " the current build");
        }
    }

    // python: the drivers' launcher, inside the server directory. A venv.old left by a swap cut short (no exchange,
    // the process gone between its two renames) is unused and unmarked: it goes first.
    if (!o.dryRun) {
        std::error_code ec;
        fs::remove_all(dir + "/" + kVenvName + kVenvOldSuffix, ec);
    }
    if (!venvReady) {
        const std::string venv = dir + "/" + kVenvName;
        if (o.dryRun) {
            s.did("make the drivers' Python environment " + venv + " with nexus_policy and nexus_rpc");
        } else {
            // Never into the venv there: pip and uv keep a package already installed at the pinned version without
            // checking its hash, so a changed file in it would outlive the lock. The old one stops being ready first
            // (its marker goes), a fresh one is made beside it from the lock, marked once every step has passed, and
            // only then put in its place; the running server's drivers use the old one until that moment.
            std::error_code ec;
            fs::remove(venv + "/" + kVenvLockMarker, ec);
            const std::string fresh = venv + kVenvFreshSuffix;
            fs::remove_all(fresh, ec);
            const auto steps = pythonSteps(uv, python3, fresh, fresh + "/bin/python", false, source);
            for (const auto& step : steps) {
                const Run p = ports.run(step, source, false);
                if (p.code != 0) {
                    fs::remove_all(fresh, ec);
                    if (&step >= &steps[steps.size() - 2])
                        return s.fail(kExitFailed, "the check of the new " + venv + " (every module nexus runs, inside "
                                                   "it; every installed file against its RECORD) failed, so it is not "
                                                   "used (its output is above)");
                    return s.fail(kExitFailed, "`" + step[0] + " " + step[1] + "` for " + venv + " exited " +
                                               std::to_string(p.code) + " (its output is above)");
                }
            }
            if (!writeFile(fresh + "/" + kVenvLockMarker, venvLock + "\n", 0644, &why) ||
                !rewriteVenvPaths(fresh, venv, &why) || !replaceDir(fresh, venv, &why)) {
                fs::remove_all(fresh, ec);
                return s.fail(kExitFailed, why);
            }
            s.did("made the drivers' Python environment " + venv);
        }
    }

    // the harness's program: the vendor's build for this machine, fetched and verified (harness_fetch.py).
    if (binary.empty() && fetchesHarness(o.harness)) {
        const std::vector<std::string> fetch = fetchCommand(venvPython, o.harness, dir);
        if (o.dryRun) {
            binary = dir + "/harness-binaries/" + o.harness + "-<version>-<platform>/" + harnessProgram(o.harness);
            s.did("fetch " + o.harness + "'s program for this machine from its vendor, verified, into " + dir +
                  "/harness-binaries");
        } else {
            const Run f = ports.run(fetch, "/", true);
            std::string path = f.out;
            while (!path.empty() && (path.back() == '\n' || path.back() == '\r' || path.back() == ' ')) path.pop_back();
            path = path.substr(path.find_last_of('\n') == std::string::npos ? 0 : path.find_last_of('\n') + 1);
            if (f.code != 0 || path.empty() || path.front() != '/')
                return s.fail(kExitFailed, "fetching " + o.harness + "'s program failed:" + lastLines(f.out, 3) +
                                               " (or pass --binary PATH to a program you installed)");
            binary = path;
            s.did("fetched " + o.harness + "'s program, verified, to " + binary);
        }
    }

    // config: the drivers file and the server's config.
    {
        DriverPaths p{venvPython, node, dir + "/current/drivers/claude/dist/src/main.js", binary};
        const std::string text = driversText(o, workspace, p);
        std::string had;
        // The Claude it runs, by its version (the check above read it): the person's own, the same in the config.
        const std::string runs =
            claudeVersion.empty() ? std::string() : ", running Claude Code " + claudeVersion + " at " + binary;
        if (!readFile(dir + "/drivers", &had)) {
            if (o.dryRun) s.did("write " + dir + "/drivers: " + o.harness + " on the account " + o.account + " in " +
                                workspace + runs);
            else if (!writeFile(dir + "/drivers", text, 0600, &why)) return s.fail(kExitFailed, why);
            else s.did("wrote " + dir + "/drivers: " + o.harness + " on the account " + o.account + " in " + workspace +
                       runs);
            s.note(tabLine(o));
            s.note(o.sandboxed ? "you are sandboxed, kept to " + workspace + " (--sandboxed)"
                               : std::string("you are admin: no sandbox (primary-admin; --sandboxed for the wall)"));
        } else if (had != text) {
            s.note(dir + "/drivers is there and setup did not write it as it is now: left as it is");
            // A drivers file from before setup named the person's own claude: its lines name none, and the driver then
            // runs the configured one or the one it finds (drivers/claude/src/claude.ts claudeToRun).
            if (o.harness == "claude" && had.find("--claude ") == std::string::npos &&
                had.find("\"--claude\"") == std::string::npos)
                s.note("its Claude driver lines name no claude, so the driver runs the configured claude or the one on its "
                       "PATH; to name it, add --claude " + binary + " to each (in a primary-driver line, \"--claude\",\"" +
                       binary + "\" after main.js)");
        }
        // The Mock provider is served only where the server's config turns it on (docs/mock.md): its line, kept with
        // what the config already says.
        if (o.harness == accounts::kMockHarness) {
            std::string config;
            const bool hadConfig = readFile(dir + "/config", &config);
            if (config.find("mock-provider on\n") == std::string::npos) {
                if (hadConfig && !config.empty() && config.back() != '\n') config += "\n";
                config += "mock-provider on\n";
                if (o.dryRun) s.did("write " + dir + "/config: mock-provider on");
                else if (!writeFile(dir + "/config", config, 0600, &why)) return s.fail(kExitFailed, why);
                else s.did("wrote " + dir + "/config: mock-provider on (the Mock provider is served)");
            }
        }
        if (o.harness == "claude" && !exists(dir + "/config")) {
            if (o.dryRun) s.did("write " + dir + "/config: claude " + binary);
            else if (!writeFile(dir + "/config", "claude " + binary + "\n", 0600, &why)) return s.fail(kExitFailed, why);
            else s.did("wrote " + dir + "/config: sign-in runs " + binary);
        }
        std::error_code ec;
        const std::string& ws = workspace;
        if (!fs::is_directory(ws)) {
            if (o.dryRun) s.did("make the workspace " + ws);
            else if (fs::create_directories(ws, ec), ec) return s.fail(kExitFailed, "cannot make " + ws + ": " + ec.message());
            else {
                ::chmod(ws.c_str(), 0700);
                s.did("made the workspace " + ws);
            }
        }
    }

    // links: the server's name, the client policy tool (docs/policy.md) and the attachment receiver on the PATH.
    if (defaultDir) {
        const std::string bin = home + "/.local/bin";
        std::vector<std::string> names = {"nexus-server", "nexus-policy"};
        // Inside WSL, the relay the Windows window runs through wsl.exe (launch_mode.h: the one program, by this name).
        if (ctx.wsl) names.push_back("nexus-link-relay");
        for (const std::string& name : names) {
            std::error_code ec;
            const std::string want = dir + "/current/bin/" + (name == "nexus-link-relay" ? "nexus-server" : name);
            const std::string link = bin + "/" + name;
            const bool there = fs::is_symlink(link, ec) || exists(link);
            const std::string at = fs::read_symlink(link, ec).string();
            if (!there) {
                if (o.dryRun) s.did("link " + link + " to " + want);
                else {
                    fs::create_directories(bin, ec);
                    fs::create_symlink(want, link, ec);
                    if (ec) return s.fail(kExitFailed, "cannot link " + link + ": " + ec.message());
                    s.did("linked " + link + " to " + want);
                }
            } else if (at != want) {
                s.note(link + " is there and is not setup's link: left as it is");
            }
        }
        std::string receiver, had;
        readFile(source + "/tools/nexus-receive", &receiver);
        if (!receiver.empty() && (!readFile(bin + "/nexus-receive", &had) || had != receiver)) {
            if (had.empty()) {
                if (o.dryRun) s.did("install " + bin + "/nexus-receive");
                else if (!writeFile(bin + "/nexus-receive", receiver, 0755, &why)) return s.fail(kExitFailed, why);
                else s.did("installed " + bin + "/nexus-receive");
            } else {
                s.note(bin + "/nexus-receive is there and differs: left as it is");
            }
        }
    }

    // login item: written under HOME, then registered (or, with --no-login-item, the server started from here).
    {
        const std::string text = ctx.macos
            ? supervision::launchdPlist(unit.launchdLabel, unit.launchdProgramPath, dir, unit.logPath, home, ctx.path)
            : supervision::systemdUnit(unit.systemdProgramPath, dir, home, ctx.path);
        std::string had;
        const bool same = readFile(unitFile, &had) && had == text;
        if (!o.loginItem) {
            // Nothing under ~/Library/LaunchAgents or ~/.config/systemd: a file there with the default label would be
            // taken by `supervise` for this server's agent, and a server of the person's own may be loaded under it.
            s.note("no login item written (--no-login-item): it would be " + unitFile);
        } else if (!serverItem) {
            s.note("no systemd here (WSL without it), so the server has no login item of its own: the window's relay "
                   "starts it whenever the window finds none serving");
        } else if (!same) {
            if (o.dryRun) s.did("write the login item " + unitFile);
            else if (!writeFile(unitFile, text, 0644, &why)) return s.fail(kExitFailed, why);
            else s.did("wrote the login item " + unitFile);
        }
        const ServerSeen now = ports.status();
        if (o.dryRun) {
            if (!now.serving)
                s.did(serverItem ? "register " + unitName + " with the service manager and start it"
                                 : "start the server from this session (no login item registered)");
        } else if (!serverItem) {
            if (!now.serving) {
                if (!ports.startHere(&why)) return s.fail(kExitFailed, "the server did not start: " + why);
                s.did(ctx.wsl ? "started the server from this session; after a restart the window's relay starts it"
                              : "started the server from this session; no login item is registered (--no-login-item), "
                                "so it does not come back after a restart");
            }
        } else if (const std::string from = ports.loadedFrom(unitName); !from.empty() && from != unitFile) {
            return s.fail(kExitRefused, "a login item named " + unitName + " is loaded from " + from + ", not " +
                          unitFile + ": that is another server's, and setup leaves it (run setup with --no-login-item, "
                          "or as the user whose server it is)");
        } else if (from.empty()) {
            if (!ports.registerItem(unitFile, unitName, &why))
                return s.fail(kExitFailed, "the login item " + unitName + " did not load: " + why);
            s.did("registered the login item " + unitName + ": the server starts now and at every login");
        } else if (!now.serving) {
            if (!ports.startItem(unitName, &why)) return s.fail(kExitFailed, "the login item did not start: " + why);
            s.did("started the login item " + unitName);
        }
        // The window's login item comes after the server's: one that does not load still leaves a server running.
        if (ctx.macos && defaultDir && o.loginItem) {
            const std::string clientFile = home + "/Library/LaunchAgents/" + kClientLabel + ".plist";
            const std::string clientText =
                "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
                "<plist version=\"1.0\">\n<dict>\n"
                "    <key>Label</key>\n    <string>" + std::string(kClientLabel) + "</string>\n"
                "    <key>AssociatedBundleIdentifiers</key>\n"
                "    <string>" + std::string(supervision::kBundleIdentifier) + "</string>\n"
                "    <key>LimitLoadToSessionType</key>\n    <string>Aqua</string>\n"
                "    <key>ProcessType</key>\n    <string>Interactive</string>\n"
                "    <key>RunAtLoad</key>\n    <true/>\n"
                "    <key>ProgramArguments</key>\n    <array>\n"
                "        <string>" + dir + "/" + builds::kStable + "/" + builds::kAppProgram + "</string>\n"
                "    </array>\n</dict>\n</plist>\n";
            std::string hadClient;
            if (!readFile(clientFile, &hadClient)) {
                if (o.dryRun) s.did("write the window's login item " + clientFile);
                else if (!writeFile(clientFile, clientText, 0644, &why)) return s.fail(kExitFailed, why);
                else s.did("wrote the window's login item " + clientFile);
            } else if (hadClient != clientText) {
                s.note(clientFile + " is there and differs: left as it is");
            }
            // Asked of the service manager in a dry run too (a read), so that it says the window's registration.
            if (ports.loadedFrom(kClientLabel).empty()) {
                if (o.dryRun) {
                    s.did("register the window's login item " + std::string(kClientLabel) + " (nexus starts hidden at "
                          "login, and now)");
                } else if (!ports.registerItem(clientFile, kClientLabel, &why)) {
                    return s.fail(kExitFailed, "the window's login item did not load: " + why);
                } else {
                    s.did("loaded the window's login item: nexus starts hidden at login, and now");
                }
            }
        }
        // Inside WSL the window is the Windows build's (--window, below), never this one.
        if (!ctx.macos && !ctx.wsl && ctx.window && defaultDir) {
            // The Linux window's login item (left out with --no-login-item), and the browser check and the desktop's
            // shortcut that shows it, which a window started by hand needs as much as one started at login.
            const std::string program = dir + "/" + builds::kStable + "/" + builds::kBinProgram;
            if (o.loginItem) {
                const std::string clientFile = home + "/.config/systemd/user/" + kWindowUnitName;
                const std::string clientText = windowUnit(program, home, ctx.path);
                std::string hadClient;
                if (!readFile(clientFile, &hadClient)) {
                    if (o.dryRun) s.did("write the window's login item " + clientFile);
                    else if (!writeFile(clientFile, clientText, 0644, &why)) return s.fail(kExitFailed, why);
                    else s.did("wrote the window's login item " + clientFile);
                } else if (hadClient != clientText) {
                    s.note(clientFile + " is there and differs: left as it is");
                }
                if (ports.loadedFrom(kWindowUnitName).empty()) {
                    if (o.dryRun) {
                        s.did("register the window's login item " + std::string(kWindowUnitName) + " (nexus starts "
                              "hidden in each Wayland session)");
                    } else if (!ports.registerItem(clientFile, kWindowUnitName, &why)) {
                        return s.fail(kExitFailed, "the window's login item did not load: " + why);
                    } else {
                        s.did("loaded the window's login item: nexus starts hidden in each Wayland session, and now if "
                              "one is up");
                    }
                }
            }
            // browser: the sign-in page opens in this machine's default browser, through xdg-open, and its page returns
            // to this machine; with none, Enter on the card opens nothing. Said here, where the AI installing reads it.
            if (const std::string mime = ports.which("xdg-mime"); mime.empty()) {
                s.note("browser: xdg-open is missing (sudo apt install xdg-utils), and the sign-in page opens through "
                       "it in this machine's default browser");
            } else if (const Run https = ports.run({mime, "query", "default", "x-scheme-handler/https"}, "/", true);
                       https.code != 0 || trimmed(https.out).empty()) {
                s.note("browser: this desktop has no default web browser, and the sign-in page opens in one on this "
                       "machine: install one (sudo apt install firefox), or set one (xdg-settings set "
                       "default-web-browser firefox.desktop)");
            }
            // hotkey: no Wayland client takes a key itself, so the desktop's shortcut runs `nexus --toggle`.
            const std::string toggle = program + " --toggle";
            const std::string gsettings = ports.which("gsettings");
            const std::string desktop = lowered(ctx.desktop);
            const bool named = !desktop.empty();
            const bool gnome = (!named || desktop.find("gnome") != std::string::npos) && !gsettings.empty() &&
                ports.run({gsettings, "get", kGnomeKeysSchema, "custom-keybindings"}, "/", true).code == 0;
            const bool kde = desktop.find("kde") != std::string::npos;
            if (kde && o.dryRun) {
                s.did("bind Alt-` in KDE to `" + toggle + "` (kglobalaccel), and take Alt-` and Alt-~ from KWin's \"" +
                      kKdeWalk + "\" and its reverse");
            } else if (kde) {
                const KdeHotkey k = kdeHotkey(ports.which("busctl"), home, toggle,
                                              [&](const std::vector<std::string>& argv) { return ports.run(argv, "/", true); });
                for (const std::string& line : k.did) s.did(line);
                if (!k.reached) s.note("hotkey: " + hotkeyStep(desktop, toggle));
                if (!k.undo.empty()) s.note("hotkey: to undo this, run: " + k.undo);
                if (!k.fail.empty())
                    return s.fail(kExitFailed, "KDE's shortcut for Alt-` could not be set: " + k.fail + "; bind Alt-` "
                                  "to `" + toggle + "` in System Settings, Keyboard, Shortcuts, and run setup again");
            } else if (!gnome) {
                s.note("hotkey: " + hotkeyStep(desktop, toggle));
            } else if (o.dryRun) {
                s.did("bind Alt-` in GNOME to `" + toggle + "` (gsettings), and take Alt-` and Alt-Escape from GNOME's window keys");
            } else {
                const std::string keySchema = std::string(kGnomeKeysSchema) + ".custom-keybinding:" + kGnomeKeyPath;
                const Run list = ports.run({gsettings, "get", kGnomeKeysSchema, "custom-keybindings"}, "/", true);
                const Run command = ports.run({gsettings, "get", keySchema, "command"}, "/", true);
                const Run binding = ports.run({gsettings, "get", keySchema, "binding"}, "/", true);
                bool listChanged = false;
                const std::string wanted = gvariantList(trimmed(list.out), kGnomeKeyPath, true, &listChanged);
                const bool same = !listChanged && command.code == 0 && trimmed(command.out) == gvariantString(toggle) &&
                                  binding.code == 0 && trimmed(binding.out) == gvariantString(kGnomeBinding);
                if (!same) {
                    const std::vector<std::vector<std::string>> sets = {
                        {gsettings, "set", keySchema, "name", gvariantString("Nexus")},
                        {gsettings, "set", keySchema, "command", gvariantString(toggle)},
                        {gsettings, "set", keySchema, "binding", gvariantString(kGnomeBinding)},
                        {gsettings, "set", kGnomeKeysSchema, "custom-keybindings", wanted},
                    };
                    for (const auto& set : sets) {
                        const Run done = ports.run(set, "/", true);
                        if (done.code != 0)
                            return s.fail(kExitFailed, "GNOME's shortcut for Alt-` could not be set (gsettings set " +
                                          set[2] + " " + set[3] + " exited " + std::to_string(done.code) + ":" +
                                          lastLines(done.out, 3) + "): bind Alt-` to `" + toggle + "` in Settings, "
                                          "Keyboard, Custom Shortcuts, and run setup again");
                    }
                    s.did("bound Alt-` in GNOME to `" + toggle + "` (Settings, Keyboard, Custom Shortcuts: nexus)");
                }
                // GNOME's own window keys are taken before any window sees them, so nexus takes back the two it binds
                // as on a Mac: Alt-` (GNOME's next window of the same app; Super-` keeps doing that) and Alt-Escape,
                // the stop key (Command-Escape, AGENTS.md; GNOME's "switch windows directly", which Alt-Tab also does).
                // Each one taken prints the line that gives GNOME back exactly the list it read, as KDE's does.
                struct Taken {
                    const char* key;
                    const char* binding;
                    const char* name;
                    const char* did;
                };
                for (const Taken& t : {Taken{"switch-group", "<Alt>Above_Tab", "Alt-`",
                                             "took Alt-` from GNOME's \"switch windows of an application\", which "
                                             "keeps Super-`"},
                                       Taken{"cycle-windows", "<Alt>Escape", "Alt-Escape",
                                             "took Alt-Escape (nexus's stop) from GNOME's \"switch windows "
                                             "directly\", which Alt-Tab also does"}}) {
                    const Run had = ports.run({gsettings, "get", kGnomeWmSchema, t.key}, "/", true);
                    bool changed = false;
                    const std::string left = gvariantList(trimmed(had.out), t.binding, false, &changed);
                    if (had.code != 0 || !changed) continue;
                    const Run done = ports.run({gsettings, "set", kGnomeWmSchema, t.key, left}, "/", true);
                    if (done.code != 0)
                        return s.fail(kExitFailed, std::string("GNOME keeps ") + t.name + " for itself (gsettings set " +
                                      kGnomeWmSchema + " " + t.key + " exited " + std::to_string(done.code) + ":" +
                                      lastLines(done.out, 3) + ")");
                    s.did(t.did);
                    s.note(std::string("hotkey: to give ") + t.name + " back to GNOME, run: " +
                           shellLine({"gsettings", "set", kGnomeWmSchema, t.key, trimmed(had.out)}));
                }
            }
        }
    }

    // confirm: SERVING.
    if (!o.dryRun) {
        ServerSeen last;
        if (!confirmServing(ports, &last))
            return s.fail(kExitFailed, std::string(last.serving ? "the server is still draining" : "the server is not serving") +
                                       " after " + std::to_string(ports.confirmMs / 1000) + " s: " + dir +
                                       "/server.log says why");
        s.note("SERVING: build " + (last.build.empty() ? std::string("none") : last.build));
    }

    // window (WSL): in the Run key, so that it starts hidden at login, and started now, once the server serves.
    if (ctx.wsl) {
        // Windows programs are run from a Windows folder: started in a Linux one, they warn and fall back to their own.
        const std::string cwd = exists("/mnt/c") ? "/mnt/c" : "/";
        const std::string quoted = "\"" + windowThere + "\"";
        if (!o.loginItem) {
            s.note("no login item for the window (--no-login-item): start " + windowThere + " yourself after a restart");
        } else {
            const Run q = ports.run({"reg.exe", "query", kRunKey, "/v", kRunValue}, cwd, true);
            if (q.code == 0 && q.out.find(quoted) != std::string::npos) {
                // already there
            } else if (q.code == 0) {
                s.note(std::string(kRunKey) + "\\" + kRunValue + " is there and starts another program: left as it is");
            } else if (o.dryRun) {
                s.did("put the window in " + std::string(kRunKey) + " as " + kRunValue + ", so it starts at login");
            } else {
                const Run a = ports.run({"reg.exe", "add", kRunKey, "/v", kRunValue, "/t", "REG_SZ", "/d", quoted, "/f"},
                                        cwd, true);
                if (a.code != 0) return s.fail(kExitFailed, "reg.exe add " + std::string(kRunKey) + ": " + lastLines(a.out, 3));
                s.did("put the window in " + std::string(kRunKey) + " as " + kRunValue + ": nexus starts hidden at login");
            }
        }
        const Run t = ports.run({"tasklist.exe", "/FI", "IMAGENAME eq nexus.exe", "/NH"}, cwd, true);
        if (t.code == 0 && t.out.find("nexus.exe") != std::string::npos) {
            // running
        } else if (o.dryRun) {
            s.did("start the window " + windowThere);
        } else {
            std::string single = windowThere;   // in PowerShell's single quotes, a quote is written twice
            for (std::size_t at = 0; (at = single.find('\'', at)) != std::string::npos; at += 2) single.insert(at, 1, '\'');
            const Run st = ports.run({"powershell.exe", "-NoProfile", "-NonInteractive", "-Command",
                                      "Start-Process -FilePath '" + single + "'"}, cwd, true);
            if (st.code != 0) return s.fail(kExitFailed, "the window did not start: " + lastLines(st.out, 3));
            s.did("started the window " + windowThere + " (hidden until its shortcut)");
        }
    }

    // next.
    const std::string& acct = o.account;
    const std::string_view product = accounts::productName(o.harness);
    const std::string harness = product.empty() ? o.harness : std::string(product);
    if (ctx.wsl) {
        r.out.push_back("next: press Alt-` (Alt and the key left of 1) to show nexus, and sign in to your " + harness +
                        " account (" + acct + ") in the card it shows. That is all; then type to your AI there.");
    } else if (ctx.macos) {
        if (o.loginItem && defaultDir) {
            r.out.push_back("next: press Command-` (the key left of 1) to show nexus, and sign in to your " + harness +
                            " account (" + acct + ") in the card it shows. That is all; then type to your AI there.");
        } else {
            r.out.push_back("next: open " + dir + "/current/Nexus.app, press Command-` (the key left of 1), and sign in"
                            " to your " + harness + " account (" + acct + ") in the card it shows.");
        }
    } else if (ctx.window && o.loginItem && defaultDir) {
        r.out.push_back("next: press Alt-` (Alt and the key left of 1) to show nexus, and sign in to your " + harness +
                        " account (" + acct + ") in the card it shows. That is all; then type to your AI there.");
    } else if (ctx.window && defaultDir) {
        // --no-login-item: nothing starts the window, so it is started by hand, and the hotkey setup bound (or named
        // the line for) shows it.
        r.out.push_back("next: run " + dir + "/current/bin/nexus in your desktop session (nothing starts it at login), "
                        "press Alt-` (Alt and the key left of 1) to show it, and sign in to your " + harness +
                        " account (" + acct + ") in the card it shows.");
    } else if (ctx.window) {
        r.out.push_back("next: run " + dir + "/current/bin/nexus in your desktop session, show it with " + dir +
                        "/current/bin/nexus --toggle, and sign in to your " + harness + " account (" + acct +
                        ") in the card it shows.");
    } else {
        r.out.push_back("next: this machine runs the server only (this build has no window). On your Mac, ask your AI to "
                        "connect nexus to `" + (ctx.hostName.empty() ? std::string("this machine") : ctx.hostName) +
                        "` (docs/setup.md, Linux, step 4), then sign in to your " + harness +
                        " account (" + acct + ") in the card nexus shows.");
        if (serverItem)
            r.out.push_back("to keep it running while you are logged out: `loginctl enable-linger` (the one step that "
                            "may ask for your password)");
    }
    return r.exit;
}

// The real ports.

namespace {

Run runReal(const std::vector<std::string>& argv, const std::string& cwd, bool capture) {
    Run out;
    int fds[2] = {-1, -1};
    if (capture) {
        if (::pipe(fds) != 0) return out;
        (void)::fcntl(fds[0], F_SETFD, FD_CLOEXEC);
        (void)::fcntl(fds[1], F_SETFD, FD_CLOEXEC);
    }
    const pid_t pid = ::fork();
    if (pid < 0) {
        if (capture) {
            ::close(fds[0]);
            ::close(fds[1]);
        }
        return out;
    }
    if (pid == 0) {
        if (capture) {
            ::dup2(fds[1], 1);
            ::dup2(fds[1], 2);
            ::close(fds[0]);
            ::close(fds[1]);
        } else {
            ::dup2(2, 1);
        }
        const int devnull = ::open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            ::dup2(devnull, 0);
            if (devnull > 2) ::close(devnull);
        }
        if (!cwd.empty() && ::chdir(cwd.c_str()) != 0) _exit(127);
        std::vector<char*> args;
        for (const std::string& a : argv) args.push_back(const_cast<char*>(a.c_str()));
        args.push_back(nullptr);
        ::execvp(args[0], args.data());
        _exit(127);
    }
    if (capture) {
        ::close(fds[1]);
        char buf[65536];
        for (;;) {
            const ssize_t n = ::read(fds[0], buf, sizeof buf);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            out.out.append(buf, static_cast<std::size_t>(n));
        }
        ::close(fds[0]);
    }
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    out.code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    return out;
}

std::string whichOn(const std::string& path, const std::string& program) {
    if (program.find('/') != std::string::npos) return executable(program) ? program : std::string();
    std::istringstream in(path);
    for (std::string d; std::getline(in, d, ':');) {
        if (d.empty()) continue;
        const std::string p = d + "/" + program;
        struct stat st{};
        if (::stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode) && executable(p)) return p;
    }
    return std::string();
}

// The server started from this session: `supervise --start` detached into its own session, its output into
// server.log.
bool startDetached(const std::string& dir, std::string* why) {
    const std::string program = dir + "/current/bin/nexus-server";
    const std::string log = dir + "/server.log";
    const pid_t pid = ::fork();
    if (pid < 0) {
        *why = std::string("fork: ") + std::strerror(errno);
        return false;
    }
    if (pid == 0) {
        ::setsid();
        if (::fork() != 0) _exit(0);
        const int devnull = ::open("/dev/null", O_RDONLY);
        const int out = ::open(log.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
        if (devnull >= 0) {
            ::dup2(devnull, 0);
            if (devnull > 2) ::close(devnull);
        }
        if (out >= 0) {
            ::dup2(out, 1);
            ::dup2(out, 2);
            if (out > 2) ::close(out);
        }
        ::execl(program.c_str(), program.c_str(), "supervise", "--start", "--dir", dir.c_str(), static_cast<char*>(nullptr));
        _exit(127);
    }
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    return true;
}

} // namespace

Ports realPorts(const Context& ctx) {
    Ports p;
    p.run = runReal;
    p.which = [path = ctx.path](const std::string& program) { return whichOn(path, program); };
    const std::string dir = trimSlash(ctx.serverDir);
    const std::string uid = std::to_string(::getuid());
    if (ctx.macos) {
        p.loadedFrom = [uid](const std::string& label) {
            const Run print = runReal({"/bin/launchctl", "print", "gui/" + uid + "/" + label}, "/", true);
            if (print.code != 0) return std::string();
            // `path = <plist>` names the file it was loaded from.
            std::istringstream in(print.out);
            for (std::string line; std::getline(in, line);) {
                const auto at = line.find("path = ");
                if (at != std::string::npos && line.find_first_not_of(" \t") == at) return line.substr(at + 7);
            }
            return std::string("(a file launchctl does not name)");
        };
        p.registerItem = [uid](const std::string& file, const std::string&, std::string* why) {
            const Run b = runReal({"/bin/launchctl", "bootstrap", "gui/" + uid, file}, "/", true);
            if (b.code != 0) *why = "launchctl bootstrap gui/" + uid + " " + file + ": " + lastLines(b.out, 3);
            return b.code == 0;
        };
        p.startItem = [uid](const std::string& label, std::string* why) {
            const Run k = runReal({"/bin/launchctl", "kickstart", "gui/" + uid + "/" + label}, "/", true);
            if (k.code != 0) *why = "launchctl kickstart: " + lastLines(k.out, 3);
            return k.code == 0;
        };
    } else {
        p.loadedFrom = [](const std::string& unit) {
            const Run e = runReal({"systemctl", "--user", "show", "-p", "LoadState", "-p", "FragmentPath", "-p",
                                   "UnitFileState", unit}, "/", true);
            if (e.code != 0 || e.out.find("LoadState=loaded") == std::string::npos) return std::string();
            // systemd reads a unit file the moment it is asked about it, so "loaded" alone is true of the file setup
            // has just written, and setup then only started the server and never enabled it: it did not come back at
            // the next login. The service manager knows the login item once it is enabled; one that is not (a file
            // just written, or a server an earlier setup started without enabling) is registered by setup now.
            if (e.out.find("UnitFileState=enabled") == std::string::npos &&
                e.out.find("UnitFileState=linked") == std::string::npos)
                return std::string();
            const auto at = e.out.find("FragmentPath=");
            if (at == std::string::npos) return std::string("(a file systemctl does not name)");
            const auto end = e.out.find('\n', at);
            return e.out.substr(at + 13, end == std::string::npos ? std::string::npos : end - at - 13);
        };
        p.registerItem = [](const std::string&, const std::string& unit, std::string* why) {
            const Run d = runReal({"systemctl", "--user", "daemon-reload"}, "/", true);
            if (d.code != 0) {
                *why = "systemctl --user daemon-reload: " + lastLines(d.out, 3) + " (with no user manager, run setup "
                       "with --no-login-item)";
                return false;
            }
            const Run e = runReal({"systemctl", "--user", "enable", "--now", unit}, "/", true);
            if (e.code != 0) *why = "systemctl --user enable --now " + unit + ": " + lastLines(e.out, 3);
            return e.code == 0;
        };
        p.startItem = [](const std::string& unit, std::string* why) {
            const Run s = runReal({"systemctl", "--user", "start", unit}, "/", true);
            if (s.code != 0) *why = "systemctl --user start " + unit + ": " + lastLines(s.out, 3);
            return s.code == 0;
        };
    }
    p.startHere = [dir](std::string* why) { return startDetached(dir, why); };
    p.status = [dir] {
        ServerSeen seen;
        (void)install::makeControl(dir)->status(&seen);
        return seen;
    };
    p.nowMs = [] {
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    };
    p.sleepMs = [](std::uint64_t ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); };
    return p;
}

std::string help() {
    // The Mock provider (--harness mock, --auto-sign-in) is for testing nexus itself and is not offered here: an AI
    // installing nexus for a person reads this help, and a person never sees the Mock (docs/mock.md).
    return "nexus server setup [--harness claude|codex|antigravity|grok|muse] [--name NAME] [--account NAME]\n"
           "                   [--workspace DIR] [--binary PATH] [--window PATH] [--sandboxed] [--no-login-item]\n"
           "                   [--dry-run] [--dir DIR]\n"
           "  the first install of nexus on this machine, from the build tree you just built (build/nexus-server\n"
           "  setup in the checkout), in one command; a second run changes nothing:\n"
           "  1. check: on macOS, your own desktop session (else exit 3: run it there, or pass --no-login-item);\n"
           "     a build tree; no server here that setup did not make (else exit 3: use `install`); every\n"
           "     program it needs (else exit 4, each named with its install command, none needing root)\n"
           "  2. test: the build's unit tests (ctest -L unit), at least one run and none failed: the build's evidence\n"
           "  3. stage and place: the program, its helpers and the Claude driver, placed tested and made current\n"
           "  4. python: the drivers' launcher environment in DIR/venv (uv, else python3 3.11 or newer)\n"
           "  5. config: DIR/drivers for one AI, the installing harness (default claude) on the account NAME\n"
           "     (default main) in the workspace (default ~/NexusWorkspaces/<harness>); its tab is called --name NAME,\n"
           "     the name you go by, else your harness's product (Claude, ChatGPT, Gemini, Grok, Muse); you are admin\n"
           "     (no sandbox), or with --sandboxed sandboxed and kept to the workspace, as every AI added later\n"
           "  6. login item: the launch agent (macOS; and the window's, which starts it hidden) or the systemd user\n"
           "     unit (Linux; and the window's, nexus-window.service, in a build with the window, with Alt-` bound in\n"
           "     GNOME to show it), written under HOME and registered, the server's first; --no-login-item\n"
           "     registers nothing and starts the server from this session\n"
           "     inside WSL: no systemd, no login item for the server (the window's relay starts it); and the\n"
           "     Windows window (--window, its build's nexus.exe) put in the person's Run key and started\n"
           "  7. confirm SERVING, and print the person's one step: the sign-in in nexus's window\n"
           "  --dry-run says each step it would take and changes nothing\n"
           "exit statuses: 0 set up, 1 failed, 2 usage, 3 refused, 4 a program it needs is missing\n";
}

int command(const Context& ctx, const std::vector<std::string>& args, Result& r) {
    r = Result{};
    Options o;
    bool accountGiven = false;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        const bool more = i + 1 < args.size();
        if (a == "help" || a == "--help" || a == "-h") {
            std::istringstream in(help());
            for (std::string line; std::getline(in, line);) r.out.push_back(line);
            return r.exit = kExitOk;
        } else if (a == "--harness" && more) {
            o.harness = args[++i];
        } else if (a == "--name" && more) {
            o.name = args[++i];
            if (!accounts::isName(o.name)) {
                r.err.push_back("--name \"" + o.name + "\": an AI's name is 1 to 64 letters, digits, '-', '_' or '.', "
                                "not starting with '.' or '-'");
                return r.exit = kExitUsage;
            }
        } else if (a == "--account" && more) {
            o.account = args[++i];
            accountGiven = true;
        } else if (a == "--workspace" && more) {
            o.workspace = args[++i];
        } else if (a == "--binary" && more) {
            o.binary = args[++i];
        } else if (a == "--window" && more) {
            o.window = args[++i];
        } else if (a == "--sandboxed") {
            o.sandboxed = true;
        } else if (a == "--no-login-item") {
            o.loginItem = false;
        } else if (a == "--dry-run") {
            o.dryRun = true;
        } else if (a == "--auto-sign-in") {
            o.autoSignIn = true;
        } else {
            r.err.push_back("usage: nexus server setup [--harness H] [--name NAME] [--account NAME] [--workspace DIR] [--binary PATH]"
                            " [--window PATH] [--sandboxed] [--no-login-item] [--dry-run] [--auto-sign-in] [--dir DIR]   (`nexus server setup help`)");
            return r.exit = kExitUsage;
        }
    }
    if (o.harness == accounts::kMockHarness && !accountGiven) o.account = "mock";   // shown as mock@localhost
    if (o.autoSignIn && o.harness != accounts::kMockHarness) {
        r.err.push_back("--auto-sign-in is for --harness mock alone: a real provider's sign-in is always the person's");
        return r.exit = kExitUsage;
    }
    Ports ports = realPorts(ctx);
    return run(ctx, o, ports, r);
}

} // namespace nexus::server::setup
