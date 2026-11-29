#include "client_restart.h"

#include <charconv>
#include <cstdlib>
#include <cstring>

#include "tab_order.h"

#if !defined(_WIN32)
#include <cerrno>
#include <climits>
#include <csignal>
#include <fcntl.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
extern char** environ;
#endif

namespace nexus {

namespace {

constexpr std::string_view kHeader = "nexus restart 1\n";

bool readLine(std::string_view* text, std::string_view* line) {
    const auto end = text->find('\n');
    if (end == text->npos) return false;
    *line = text->substr(0, end);
    text->remove_prefix(end + 1);
    return true;
}

template <typename T>
bool number(std::string_view word, T* out) {
    const auto parsed = std::from_chars(word.data(), word.data() + word.size(), *out);
    return parsed.ec == std::errc{} && parsed.ptr == word.data() + word.size();
}

std::vector<std::string_view> words(std::string_view line) {
    std::vector<std::string_view> out;
    while (!line.empty()) {
        const auto space = line.find(' ');
        out.push_back(line.substr(0, space));
        if (space == line.npos) break;
        line.remove_prefix(space + 1);
    }
    return out;
}

} // namespace

std::string formatRestartState(const RestartState& state) {
    std::string out(kHeader);
    out += state.overlayVisible ? "overlay visible\n" : "overlay hidden\n";
    if (state.havePosition) {
        char line[160];
        std::snprintf(line, sizeof line, "window %llu %.1f %.1f %u %u\n",
            static_cast<unsigned long long>(state.display), double(state.x), double(state.y), state.width, state.height);
        out += line;
    }
    for (const auto& [name, text] : state.drafts) {
        out += "draft " + name + " " + std::to_string(text.size()) + "\n";
        out += text;
        out += '\n';
    }
    return out;
}

bool parseRestartState(std::string_view text, RestartState* state, std::string* error) {
    RestartState out;
    if (!text.starts_with(kHeader)) {
        *error = "not a restart file (its first line is not \"nexus restart 1\")";
        return false;
    }
    text.remove_prefix(kHeader.size());
    std::string_view line;
    if (!readLine(&text, &line) || (line != "overlay visible" && line != "overlay hidden")) {
        *error = "the second line is not \"overlay visible\" or \"overlay hidden\"";
        return false;
    }
    out.overlayVisible = line == "overlay visible";
    while (readLine(&text, &line)) {
        const auto w = words(line);
        if (w.size() == 6 && w[0] == "window" && !out.havePosition) {
            double x = 0, y = 0;
            // from_chars for floating point is missing from some standard libraries the window builds with.
            const std::string xs(w[2]), ys(w[3]);
            char* xe = nullptr;
            char* ye = nullptr;
            x = std::strtod(xs.c_str(), &xe);
            y = std::strtod(ys.c_str(), &ye);
            if (!number(w[1], &out.display) || *xe || *ye || xs.empty() || ys.empty() ||
                    !number(w[4], &out.width) || !number(w[5], &out.height)) {
                *error = "a malformed window line";
                return false;
            }
            out.x = float(x);
            out.y = float(y);
            out.havePosition = true;
            continue;
        }
        std::size_t bytes = 0;
        if (w.size() != 3 || w[0] != "draft" || w[1].empty() || !number(w[2], &bytes) || text.size() < bytes + 1 ||
                text[bytes] != '\n') {
            *error = "a malformed line: " + std::string(line.substr(0, 80));
            return false;
        }
        out.drafts.emplace_back(std::string(w[1]), std::string(text.substr(0, bytes)));
        text.remove_prefix(bytes + 1);
    }
    if (!text.empty()) {
        *error = "the file ends without a line feed";
        return false;
    }
    *state = std::move(out);
    return true;
}

std::vector<std::pair<std::string, std::string>> restartDrafts(const Model& model) {
    std::vector<std::pair<std::string, std::string>> out;
    for (std::size_t i = 0; i < model.tab_count(); ++i) {
        const Tab& tab = model.tab(i);
        if (tab.kind != TabKind::AI || tab.name.empty() || (tab.draft.empty() && tab.held.empty())) continue;
        std::string text = tab.held;
        if (!text.empty() && !tab.draft.empty()) text += kKeptJoin;
        text += tab.draft;
        out.emplace_back(tab.name, std::move(text));
    }
    return out;
}

void carryRestartDrafts(std::map<std::string, std::string>* kept,
        const std::vector<std::pair<std::string, std::string>>& carried) {
    for (const auto& [name, text] : carried)
        kept->emplace(name, text);  // emplace keeps what the file holds
}

std::vector<std::string> restartArguments(const std::vector<std::string>& args) {
    std::vector<std::string> out;
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "--tab" && i + 1 < args.size()) {
            ++i;
            continue;
        }
        out.push_back(args[i]);
    }
    return out;
}

std::optional<int> restartFd(const char* value) {
    if (value == nullptr) return std::nullopt;
    int fd = -1;
    if (!number(std::string_view(value), &fd) || fd < 3 || fd > 1023) return std::nullopt;
    return fd;
}

bool ClientRestart::begin(double now) {
    if (phase_ != RestartPhase::Idle) return false;
    std::string why;
    if (!ports_.save(&why)) {
        ports_.failed("the window's state could not be saved (" + why + ")");
        return false;
    }
    if (!ports_.spawn(&why)) {
        // Nothing else started: the old window gives nothing up, and takes back only what it saved.
        std::string ignored;
        ports_.reclaim(&ignored);
        ports_.failed("the new window could not be started (" + why + ")");
        return false;
    }
    ports_.release();
    phase_ = RestartPhase::Waiting;
    deadline_ = now + kRestartReadySeconds;
    return true;
}

void ClientRestart::fail(double now, std::string why) {
    why_ = std::move(why);
    ports_.stop(false);
    killed_ = false;
    phase_ = RestartPhase::Stopping;
    deadline_ = now + kRestartStopSeconds;
}

void ClientRestart::tick(double now) {
    if (phase_ == RestartPhase::Waiting) {
        switch (ports_.poll()) {
        case RestartSignal::Ready:
            phase_ = RestartPhase::Exiting;
            ports_.exit();
            return;
        case RestartSignal::Gone:
            fail(now, "the new window ended before it was up");
            return;
        case RestartSignal::None:
            if (now >= deadline_)
                fail(now, "the new window was not up within " + std::to_string(int(kRestartReadySeconds)) + " seconds");
            return;
        }
    }
    if (phase_ == RestartPhase::Stopping) {
        // The lock is taken back only once the new window has ended: two windows never both hold it.
        if (!ports_.ended()) {
            if (now >= deadline_ && !killed_) {
                ports_.stop(true);
                killed_ = true;
            }
            return;
        }
        std::string why;
        const bool back = ports_.reclaim(&why);
        phase_ = RestartPhase::Idle;
        ports_.failed(why_ + (back ? "" : "; and " + why));
    }
}

#if !defined(_WIN32)

std::string currentExecutable() {
#if defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string path(size, '\0');
    if (_NSGetExecutablePath(path.data(), &size) != 0) return {};
    path.resize(std::strlen(path.c_str()));
    return path;
#else
    char path[PATH_MAX];
    const auto n = readlink("/proc/self/exe", path, sizeof path - 1);
    return n > 0 ? std::string(path, std::size_t(n)) : std::string();
#endif
}

RestartChild::~RestartChild() {
    if (fd_ >= 0) ::close(fd_);
}

bool RestartChild::start(const std::string& program, const std::vector<std::string>& args, std::string* why) {
    if (program.empty()) {
        *why = "this process's executable is unknown";
        return false;
    }
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0) {
        *why = std::string("socketpair: ") + std::strerror(errno);
        return false;
    }
    for (int fd : pair) fcntl(fd, F_SETFD, FD_CLOEXEC);
    constexpr int kChildFd = 3;
    std::vector<std::string> env;
    const std::string variable = std::string(kRestartFdVariable) + "=";
    for (char** e = environ; e && *e; ++e)
        if (std::strncmp(*e, variable.c_str(), variable.size()) != 0) env.emplace_back(*e);
    env.push_back(variable + std::to_string(kChildFd));
    std::vector<char*> envp, argv;
    for (auto& e : env) envp.push_back(e.data());
    envp.push_back(nullptr);
    std::vector<std::string> all{program};
    all.insert(all.end(), args.begin(), args.end());
    for (auto& a : all) argv.push_back(a.data());
    argv.push_back(nullptr);

    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attr;
    posix_spawn_file_actions_init(&actions);
    posix_spawnattr_init(&attr);
    short flags = POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF;
#if defined(__APPLE__)
    flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
    for (int fd = 0; fd <= 2; ++fd) posix_spawn_file_actions_addinherit_np(&actions, fd);
#endif
    posix_spawnattr_setflags(&attr, flags);
    posix_spawnattr_setpgroup(&attr, 0);
    sigset_t none, all_signals;
    sigemptyset(&none);
    sigfillset(&all_signals);
    posix_spawnattr_setsigmask(&attr, &none);
    posix_spawnattr_setsigdefault(&attr, &all_signals);
    posix_spawn_file_actions_adddup2(&actions, pair[1], kChildFd);
    pid_t pid = -1;
    const int status = posix_spawn(&pid, program.c_str(), &actions, &attr, argv.data(), envp.data());
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attr);
    ::close(pair[1]);
    if (status != 0) {
        ::close(pair[0]);
        *why = program + ": " + std::strerror(status);
        return false;
    }
    fcntl(pair[0], F_SETFL, fcntl(pair[0], F_GETFL) | O_NONBLOCK);
    pid_ = pid;
    fd_ = pair[0];
    return true;
}

RestartSignal RestartChild::poll() {
    if (fd_ < 0) return RestartSignal::Gone;
    char byte = 0;
    const auto n = ::read(fd_, &byte, 1);
    if (n == 1 && byte == 'R') return RestartSignal::Ready;
    if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) || n == 1) return RestartSignal::Gone;
    return ended() ? RestartSignal::Gone : RestartSignal::None;
}

void RestartChild::stop(bool force) {
    if (pid_ > 0 && !reaped_) ::kill(pid_, force ? SIGKILL : SIGTERM);
}

bool RestartChild::ended() {
    if (pid_ <= 0 || reaped_) return true;
    int status = 0;
    const pid_t done = waitpid(pid_, &status, WNOHANG);
    if (done == pid_ || (done < 0 && errno == ECHILD)) reaped_ = true;
    return reaped_;
}

bool RestartParent::take() {
    const auto fd = restartFd(std::getenv(kRestartFdVariable));
    unsetenv(kRestartFdVariable);
    if (!fd || fcntl(*fd, F_GETFD) < 0) return false;
    fcntl(*fd, F_SETFD, FD_CLOEXEC);
    fd_ = *fd;
    return true;
}

void RestartParent::ready() {
    if (fd_ < 0) return;
    const char byte = 'R';
    while (::write(fd_, &byte, 1) < 0 && errno == EINTR) {}
    fcntl(fd_, F_SETFL, fcntl(fd_, F_GETFL) | O_NONBLOCK);
}

bool RestartParent::parentGone() {
    if (fd_ < 0) return true;
    char byte = 0;
    const auto n = ::read(fd_, &byte, 1);
    return n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR);
}

void RestartParent::close() {
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
}

#endif

} // namespace nexus
