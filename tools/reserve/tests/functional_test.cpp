// End-to-end functional tests driving the real C++ nexus-reserve binary alongside the packaged nexus-sandbox wall.
// Ports the former Go functional_test.go and adds regression coverage for bounded post-reap pipe drain and watchdog
// scratch cleanup.

#include "reserve.h"

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <limits.h>
#include <signal.h>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

namespace {

int g_fails = 0;
int g_passes = 0;

void check_impl(bool cond, const char* expr, int line) {
    if (cond) {
        ++g_passes;
        return;
    }
    ++g_fails;
    std::fprintf(stderr, "FAIL functional_test.cpp:%d: %s\n", line, expr);
}

#define CHECK(expr) check_impl(static_cast<bool>(expr), #expr, __LINE__)

std::string executable_path() {
#if defined(__linux__)
    char buf[PATH_MAX];
    const ssize_t n = ::readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n <= 0) return {};
    buf[n] = '\0';
    return buf;
#elif defined(__APPLE__)
    char small[4096];
    uint32_t size = sizeof small;
    if (_NSGetExecutablePath(small, &size) != 0) {
        std::string buf(size, '\0');
        if (_NSGetExecutablePath(&buf[0], &size) != 0) return {};
        buf.resize(std::strlen(buf.c_str()));
        char resolved[PATH_MAX];
        if (::realpath(buf.c_str(), resolved) == nullptr) return buf;
        return resolved;
    }
    char resolved[PATH_MAX];
    if (::realpath(small, resolved) == nullptr) return small;
    return resolved;
#else
    return {};
#endif
}

std::string dir_of(const std::string& path) {
    const auto slash = path.rfind('/');
    if (slash == std::string::npos) return {};
    if (slash == 0) return "/";
    return path.substr(0, slash);
}

void remove_tree(const std::string& path) {
    struct stat st {};
    if (::lstat(path.c_str(), &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        DIR* d = ::opendir(path.c_str());
        if (d != nullptr) {
            while (dirent* ent = ::readdir(d)) {
                if (std::strcmp(ent->d_name, ".") == 0 || std::strcmp(ent->d_name, "..") == 0) continue;
                remove_tree(path + "/" + ent->d_name);
            }
            ::closedir(d);
        }
        ::rmdir(path.c_str());
    } else {
        ::unlink(path.c_str());
    }
}

std::string make_temp_dir(const char* prefix) {
    const char* env = std::getenv("TMPDIR");
    std::string base = (env != nullptr && env[0] != '\0') ? env : "/tmp";
    while (base.size() > 1 && base.back() == '/') base.pop_back();
    std::string tmpl = base + "/" + prefix + "XXXXXX";
    std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');
    if (::mkdtemp(buf.data()) == nullptr) return {};
    char resolved[PATH_MAX];
    if (::realpath(buf.data(), resolved) == nullptr) return buf.data();
    return resolved;
}

bool copy_executable(const std::string& src, const std::string& dst) {
    std::ifstream in(src, std::ios::binary);
    if (!in) return false;
    std::ofstream out(dst, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out << in.rdbuf();
    out.close();
    if (!out) return false;
    return ::chmod(dst.c_str(), 0755) == 0;
}

bool write_file(const std::string& path, const std::string& data) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    return static_cast<bool>(out);
}

std::vector<std::string> list_scratch_dirs(const std::string& tmpdir) {
    std::vector<std::string> found;
    DIR* d = ::opendir(tmpdir.c_str());
    if (d == nullptr) return found;
    while (dirent* ent = ::readdir(d)) {
        if (std::strncmp(ent->d_name, "nexus-project-", 14) == 0) {
            found.emplace_back(ent->d_name);
        }
    }
    ::closedir(d);
    return found;
}

struct StagedBins {
    std::string temp_dir;
    std::string reserve_bin;

    ~StagedBins() {
        if (!temp_dir.empty()) remove_tree(temp_dir);
    }

    enum class InitResult { Ok, Skip, Fail };

    InitResult init() {
        const char* env_res = std::getenv("NEXUS_RESERVE_BIN");
        std::string res = (env_res != nullptr && env_res[0] != '\0') ? std::string(env_res)
                                                                     : (dir_of(executable_path()) + "/nexus-reserve");
        struct stat st {};
        if (::stat(res.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
            std::fprintf(stderr, "nexus-reserve binary not found at %s\n", res.c_str());
            return InitResult::Fail;
        }
        const std::string beside = dir_of(res) + "/nexus-sandbox";
        if (::stat(beside.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
            reserve_bin = res;
            return InitResult::Ok;
        }
        const char* env_wall = std::getenv("NEXUS_SANDBOX_BIN");
        if (env_wall == nullptr || env_wall[0] == '\0') {
            std::printf("SKIP: NEXUS_SANDBOX_BIN is unset and no nexus-sandbox beside %s\n", res.c_str());
            return InitResult::Skip;
        }
        if (::stat(env_wall, &st) != 0 || !S_ISREG(st.st_mode)) {
            std::fprintf(stderr, "NEXUS_SANDBOX_BIN does not point to a regular file: %s\n", env_wall);
            return InitResult::Fail;
        }
        temp_dir = make_temp_dir("nexus-reserve-bin-");
        if (temp_dir.empty()) return InitResult::Fail;
        reserve_bin = temp_dir + "/nexus-reserve";
        if (!copy_executable(res, reserve_bin)) return InitResult::Fail;
        if (!copy_executable(env_wall, temp_dir + "/nexus-sandbox")) return InitResult::Fail;
        return InitResult::Ok;
    }
};

struct CallResult {
    int exit_code = -1;
    std::string out;
    std::string err;
    std::int64_t elapsed_ms = 0;
};

struct Host {
    std::string root;
    std::string state;
    std::string project;
    std::string tmpdir;
    std::string reserve_bin;

    Host(const std::string& bin, const std::string& capacity) : reserve_bin(bin) {
        root = make_temp_dir("nexus-reserve-func-");
        state = root + "/state";
        project = root + "/project";
        tmpdir = root + "/tmp";
        ::mkdir(state.c_str(), 0700);
        ::mkdir((state + "/reserve").c_str(), 0700);
        ::mkdir(project.c_str(), 0700);
        ::mkdir(tmpdir.c_str(), 0700);
        write_file(state + "/reserve/capacity", capacity + "\n");
    }

    ~Host() {
        if (!root.empty()) remove_tree(root);
    }

    CallResult call(const std::string& session, const std::string& json_body) const {
        CallResult r;
        int inp[2], outp[2], errp[2];
        if (::pipe(inp) != 0) return r;
        if (::pipe(outp) != 0) {
            ::close(inp[0]);
            ::close(inp[1]);
            return r;
        }
        if (::pipe(errp) != 0) {
            ::close(inp[0]);
            ::close(inp[1]);
            ::close(outp[0]);
            ::close(outp[1]);
            return r;
        }
        const std::string session_path = state + "/reserve/" + session;
        const std::string tmp_env = "TMPDIR=" + tmpdir;
        const auto t0 = std::chrono::steady_clock::now();
        const pid_t pid = ::fork();
        if (pid == 0) {
            ::dup2(inp[0], 0);
            ::dup2(outp[1], 1);
            ::dup2(errp[1], 2);
            ::close(inp[0]);
            ::close(inp[1]);
            ::close(outp[0]);
            ::close(outp[1]);
            ::close(errp[0]);
            ::close(errp[1]);
            char* argv[] = {const_cast<char*>(reserve_bin.c_str()),
                            const_cast<char*>("mcp-call"),
                            const_cast<char*>(session_path.c_str()),
                            const_cast<char*>("test-ai"),
                            const_cast<char*>(project.c_str()),
                            nullptr};
            char* envp[] = {const_cast<char*>(tmp_env.c_str()), nullptr};
            ::execve(reserve_bin.c_str(), argv, envp);
            _exit(127);
        }
        ::close(inp[0]);
        ::close(outp[1]);
        ::close(errp[1]);
        std::size_t off = 0;
        while (off < json_body.size()) {
            const ssize_t n = ::write(inp[1], json_body.data() + off, json_body.size() - off);
            if (n < 0) {
                if (errno == EINTR) continue;
                break;
            }
            off += static_cast<std::size_t>(n);
        }
        ::close(inp[1]);

        auto drain = [](int fd, std::string& dst) {
            char buf[4096];
            for (;;) {
                const ssize_t n = ::read(fd, buf, sizeof buf);
                if (n < 0) {
                    if (errno == EINTR) continue;
                    break;
                }
                if (n == 0) break;
                dst.append(buf, static_cast<std::size_t>(n));
            }
            ::close(fd);
        };
        std::thread t_err(drain, errp[0], std::ref(r.err));
        drain(outp[0], r.out);
        t_err.join();

        int status = 0;
        while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
        }
        const auto t1 = std::chrono::steady_clock::now();
        r.elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
        if (WIFEXITED(status)) r.exit_code = WEXITSTATUS(status);
        return r;
    }
};

bool has_substr(const std::string& haystack, const std::string& needle) {
    return haystack.find(needle) != std::string::npos;
}

void check_finished(const CallResult& r, int want_exit, int line) {
    const std::string exit_field = "\"exit\":" + std::to_string(want_exit);
    const bool ok = r.exit_code == 0 && has_substr(r.out, "\"state\":\"finished\"") && has_substr(r.out, exit_field);
    if (!ok) {
        ++g_fails;
        std::fprintf(stderr, "FAIL functional_test.cpp:%d: helper exit=%d out=%s err=%s (want finished exit=%d)\n",
                     line, r.exit_code, r.out.c_str(), r.err.c_str(), want_exit);
    } else {
        ++g_passes;
    }
}

void test_run_takes_the_slots_asked(const std::string& bin) {
    Host h(bin, "8");
    check_finished(h.call("1", R"({"action":"run","slots":1,"argv":["/bin/sh","-c","exit 3"]})"), 3, __LINE__);
    check_finished(h.call("1", R"({"action":"run","argv":["/bin/sh","-c","exit 1"]})"), 1, __LINE__);

    const CallResult too_many = h.call("1", R"({"action":"run","slots":9,"argv":["/bin/true"]})");
    CHECK(too_many.exit_code == 1);
    CHECK(has_substr(too_many.err, "capacity, 8"));

    // Session 2 holds six: two are free.
    const CallResult acq = h.call("2", R"({"action":"acquire","slots":6})");
    CHECK(acq.exit_code == 0);
    CHECK(has_substr(acq.out, "\"state\":\"held\""));
    CHECK(has_substr(acq.out, "\"available\":2"));

    const CallResult no_slot = h.call("1", R"({"action":"run","slots":3,"waitSeconds":0,"argv":["/bin/true"]})");
    CHECK(no_slot.exit_code == nexus::reserve::kNoSlotExit);
    CHECK(no_slot.out.empty());
    CHECK(has_substr(no_slot.err, "no slot"));
    CHECK(has_substr(no_slot.err, "2 were free"));

    check_finished(h.call("1", R"({"action":"run","slots":2,"argv":["/bin/sh","-c","exit 0"]})"), 0, __LINE__);

    const CallResult excl = h.call("1", R"({"action":"run","exclusive":true,"waitSeconds":0,"argv":["/bin/true"]})");
    CHECK(excl.exit_code == nexus::reserve::kNoSlotExit);
    CHECK(has_substr(excl.err, "asked for 8"));
    CHECK(list_scratch_dirs(h.tmpdir).empty());
}

void test_run_grant_wall_and_deadline(const std::string& bin) {
    Host h(bin, "1");
    const std::string outside = h.root + "/outside";
    CHECK(write_file(outside, "private fixture"));

    const CallResult blocked =
        h.call("1", std::string(R"({"action":"sandbox","argv":["/bin/cat",")") + outside + R"("]})");
    CHECK(blocked.exit_code == 0);
    CHECK(!has_substr(blocked.out, "\"exit\":0"));
    CHECK(!has_substr(blocked.out, "private fixture"));

    const CallResult timed_out = h.call("1", R"({"action":"sandbox","seconds":1,"argv":["/bin/sleep","10"]})");
    CHECK(timed_out.exit_code == 1);
    CHECK(has_substr(timed_out.err, "timed out"));

    check_finished(h.call("1", R"({"action":"run","slots":1,"argv":["true"]})"), 0, __LINE__);
    CHECK(list_scratch_dirs(h.tmpdir).empty());
}

void test_bounded_post_reap_pipe_drain(const std::string& bin) {
    Host h(bin, "1");
    const bool have_setsid = (::access("/usr/bin/setsid", X_OK) == 0 || ::access("/bin/setsid", X_OK) == 0);
    if (!have_setsid) {
        std::printf("skip bounded post-reap setsid test (no setsid binary)\n");
        return;
    }
    const CallResult r = h.call(
        "1",
        R"({"action":"run","slots":1,"seconds":5,"argv":["/bin/sh","-c","setsid sh -c 'echo $$ > bg.pid; exec sleep 40' </dev/null & echo started"]})");
    // Clean up the escaped background sleep immediately so it never lingers.
    {
        std::ifstream pidf(h.project + "/bg.pid");
        long bg_pid = 0;
        if (pidf >> bg_pid && bg_pid > 1) ::kill(static_cast<pid_t>(bg_pid), SIGKILL);
    }
    check_finished(r, 0, __LINE__);
    CHECK(has_substr(r.out, "started"));
    // Must return in ~1s (WaitDelay bound), NEVER 40s!
    CHECK(r.elapsed_ms < 5000);
    CHECK(list_scratch_dirs(h.tmpdir).empty());
    std::printf("bounded post-reap drain completed in %lld ms\n", static_cast<long long>(r.elapsed_ms));
}

void test_watchdog_cleans_scratch_on_helper_kill(const std::string& bin) {
    Host h(bin, "1");
    int inp[2];
    CHECK(::pipe(inp) == 0);
    const std::string session_path = h.state + "/reserve/1";
    const std::string tmp_env = "TMPDIR=" + h.tmpdir;
    const pid_t pid = ::fork();
    if (pid == 0) {
        ::dup2(inp[0], 0);
        ::close(inp[0]);
        ::close(inp[1]);
        const int devnull = ::open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            ::dup2(devnull, 1);
            ::dup2(devnull, 2);
            ::close(devnull);
        }
        char* argv[] = {const_cast<char*>(bin.c_str()),
                        const_cast<char*>("mcp-call"),
                        const_cast<char*>(session_path.c_str()),
                        const_cast<char*>("test-ai"),
                        const_cast<char*>(h.project.c_str()),
                        nullptr};
        char* envp[] = {const_cast<char*>(tmp_env.c_str()), nullptr};
        ::execve(bin.c_str(), argv, envp);
        _exit(127);
    }
    ::close(inp[0]);
    const std::string req = R"({"action":"sandbox","seconds":30,"argv":["/bin/sleep","30"]})";
    const ssize_t w = ::write(inp[1], req.data(), req.size());
    (void)w;
    ::close(inp[1]);

    bool saw_scratch = false;
    for (int i = 0; i < 60; ++i) {
        if (!list_scratch_dirs(h.tmpdir).empty()) {
            saw_scratch = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    CHECK(saw_scratch);
    ::kill(pid, SIGKILL);
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }

    bool cleaned = false;
    for (int i = 0; i < 80; ++i) {
        if (list_scratch_dirs(h.tmpdir).empty()) {
            cleaned = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    CHECK(cleaned);
}

void test_fast_command_poll_latency(const std::string& bin) {
    Host h(bin, "1");
    std::int64_t total_ms = 0;
    for (int i = 0; i < 4; ++i) {
        const CallResult r = h.call("1", R"({"action":"sandbox","argv":["/bin/true"]})");
        check_finished(r, 0, __LINE__);
        total_ms += r.elapsed_ms;
    }
    // With the old 250ms sleep poll, 4 runs took > 1000ms even for /bin/true.
    std::printf("4 fast sandbox runs completed in %lld ms total\n", static_cast<long long>(total_ms));
    CHECK(list_scratch_dirs(h.tmpdir).empty());
}

}  // namespace

int main() {
    StagedBins bins;
    const auto init_res = bins.init();
    if (init_res == StagedBins::InitResult::Skip) return 0;
    if (init_res == StagedBins::InitResult::Fail) return 1;
    test_run_takes_the_slots_asked(bins.reserve_bin);
    test_run_grant_wall_and_deadline(bins.reserve_bin);
    test_bounded_post_reap_pipe_drain(bins.reserve_bin);
    test_watchdog_cleans_scratch_on_helper_kill(bins.reserve_bin);
    test_fast_command_poll_latency(bins.reserve_bin);
    if (g_fails != 0) {
        std::fprintf(stderr, "%d failed, %d passed\n", g_fails, g_passes);
        return 1;
    }
    std::printf("ok %d\n", g_passes);
    return 0;
}
