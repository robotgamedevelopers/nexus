// Standalone nexus-tools host runner built on core::platform (not linked into the in-process broker).
#include "app/toolkit/host_runner.h"

#include "core/platform/platform.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <poll.h>
#include <unistd.h>
#endif

namespace nexus::app::toolkit {
namespace {

constexpr std::size_t kMaxCapture = 4u * 1024u * 1024u;

void read_chunk(const core::platform::Handle& h, std::string& dst, std::size_t cap, bool& open_flag) {
    if (!open_flag) return;
    char buf[4096];
    std::size_t got = 0;
    const auto rs = core::platform::read_some(h, buf, std::min<std::size_t>(sizeof buf, cap), got);
    if (!rs.ok() || got == 0) {
        open_flag = false;
        return;
    }
    if (dst.size() < kMaxCapture) {
        dst.append(buf, std::min<std::size_t>(got, kMaxCapture - dst.size()));
    }
}

#if defined(_WIN32)
std::wstring widen_utf8(std::string_view s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &w[0], n);
    return w;
}
#endif

}  // namespace

bool StandaloneHostRunner::executable_path(std::string& out, std::string& error) const {
    const core::platform::Status s = core::platform::self_path(out);
    if (!s.ok()) {
        error = s.what;
        return false;
    }
    return true;
}

bool StandaloneHostRunner::make_temp_dir(std::string_view prefix, std::string& out, std::string& error) const {
    out.clear();
    error.clear();
#if defined(_WIN32)
    std::string base;
    if (!core::platform::environment_value("TMP", base) || base.empty()) {
        if (!core::platform::environment_value("TEMP", base) || base.empty()) base = ".";
    }
    while (base.size() > 1 && (base.back() == '\\' || base.back() == '/')) base.pop_back();
    constexpr char kHex[] = "0123456789abcdef";
    for (int attempt = 0; attempt < 32; ++attempt) {
        unsigned char raw[8];
        const auto rs = core::platform::random_bytes(raw, sizeof raw);
        if (!rs.ok()) {
            error = rs.what;
            return false;
        }
        std::string candidate = base + "\\" + std::string(prefix);
        for (unsigned char b : raw) {
            candidate.push_back(kHex[b >> 4]);
            candidate.push_back(kHex[b & 0x0fu]);
        }
        const std::wstring wide = widen_utf8(candidate);
        if (!wide.empty() && CreateDirectoryW(wide.c_str(), nullptr)) {
            out = std::move(candidate);
            return true;
        }
        const DWORD last = GetLastError();
        if (last != ERROR_ALREADY_EXISTS) {
            error = "CreateDirectoryW failed (" + std::to_string(last) + ")";
            return false;
        }
    }
    error = "failed to create unique temporary directory";
    return false;
#else
    std::string base;
    if (!core::platform::environment_value("TMPDIR", base) || base.empty()) base = "/tmp";
    while (base.size() > 1 && base.back() == '/') base.pop_back();
    std::string tmpl = (base == "/" ? "/" : base + "/") + std::string(prefix) + "XXXXXX";
    if (::mkdtemp(&tmpl[0]) == nullptr) {
        error = std::string("mkdtemp: ") + std::strerror(errno);
        return false;
    }
    out = std::move(tmpl);
    return true;
#endif
}

void StandaloneHostRunner::remove_dir(const std::string& path) const {
    if (!path.empty()) (void)core::platform::remove_tree(path);
}

HostOutput StandaloneHostRunner::run(const HostCommand& cmd) const {
    HostOutput out;
    if (cmd.program.empty()) {
        out.error = "empty program path";
        return out;
    }
    core::platform::Handle in_a, in_b, out_a, out_b;
    if (const auto s = core::platform::local_pair(in_a, in_b); !s.ok()) {
        out.error = s.what;
        return out;
    }
    if (const auto s = core::platform::local_pair(out_a, out_b); !s.ok()) {
        out.error = s.what;
        return out;
    }

    core::platform::SpawnOptions opts;
    opts.argv = cmd.argv;
    if (opts.argv.empty()) opts.argv.push_back(cmd.program);
    else opts.argv[0] = cmd.program;
    opts.inherit_environment = false;
    opts.environment = cmd.env;
    opts.directory = cmd.cwd;
    opts.handles = {{0, in_b.get()}, {1, out_b.get()}, {2, out_b.get()}};

    core::platform::Process proc;
    const core::platform::Status sp = core::platform::Process::spawn(opts, proc);
    in_b.reset();
    out_b.reset();
    in_a.reset();
    if (!sp.ok()) {
        out.error = sp.what;
        return out;
    }

    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(cmd.timeout_seconds <= 0 ? 10 : cmd.timeout_seconds);
    core::platform::ExitStatus es{};
    bool ended = false;
    bool out_open = true;
    while (!ended) {
#if defined(_WIN32)
        bool prog = false;
        if (out_open) {
            DWORD avail = 0;
            if (!PeekNamedPipe(reinterpret_cast<HANDLE>(out_a.get()), nullptr, 0, nullptr, &avail, nullptr)) {
                out_open = false;
            } else if (avail > 0) {
                read_chunk(out_a, out.combined_output, avail, out_open);
                prog = true;
            }
        }
#else
        if (out_open) {
            const auto now = std::chrono::steady_clock::now();
            int wait_ms = 10;
            if (now >= deadline) {
                wait_ms = 0;
            } else {
                const auto rem_ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
                if (rem_ms < wait_ms) wait_ms = static_cast<int>(rem_ms);
            }
            struct pollfd pfd{static_cast<int>(out_a.get()), POLLIN, 0};
            (void)::poll(&pfd, 1, wait_ms);
            if ((pfd.revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
                read_chunk(out_a, out.combined_output, 4096, out_open);
            }
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
#endif
        const auto ps = proc.poll(ended, es);
        if (!ps.ok()) {
            out.error = ps.what;
            break;
        }
        if (ended) break;
        if (std::chrono::steady_clock::now() >= deadline) {
            out.timed_out = true;
            (void)proc.kill_group();
            (void)proc.wait(es);
            break;
        }
#if defined(_WIN32)
        if (!prog) ::Sleep(5);
#endif
    }
    while (out_open) read_chunk(out_a, out.combined_output, 4096, out_open);
    if (out.error.empty()) {
        out.exit_code = out.timed_out ? -1 : (es.signaled ? (128 + es.code) : es.code);
    }
    return out;
}

}  // namespace nexus::app::toolkit
