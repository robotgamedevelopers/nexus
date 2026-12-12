#include "service_validator.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#if defined(__APPLE__)
#include <cerrno>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace nexus::app::cutover {

namespace {

using core::boot::Service;
using core::platform::Code;
using core::platform::Status;

Status refuse(const std::string& msg) {
    return Status{Code::invalid, 0, msg};
}

bool contains_placed_build_segment(const std::string& text) {
    return text.find("/cores/") != std::string::npos ||
           text.find("/apps/") != std::string::npos ||
           text.find(".so") != std::string::npos ||
           text.find(".dylib") != std::string::npos ||
           text.find("libnexus_application") != std::string::npos ||
           text.find("nexus_app_host") != std::string::npos;
}

#if defined(__APPLE__)
Status run_plutil_lint(const std::string& plist_path) {
    const pid_t pid = ::fork();
    if (pid < 0) return Status{Code::os, 0, "fork failed for plutil"};
    if (pid == 0) {
        const char* argv[] = {"/usr/bin/plutil", "-lint", "-s", plist_path.c_str(), nullptr};
        ::execv("/usr/bin/plutil", const_cast<char* const*>(argv));
        ::_exit(127);
    }
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            return Status{Code::os, errno, "waitpid failed for plutil"};
        }
    }
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        return Status{};
    }
    return refuse("plutil -lint rejected launchd plist: " + plist_path);
}
#endif

}  // namespace

Status validate_service_definition(
    Service kind,
    const std::string& content,
    const std::string& expected_home_dir) {
    if (expected_home_dir.empty() || expected_home_dir[0] != '/') {
        return refuse("service validator: expected_home_dir must be an absolute path");
    }
    std::string home = expected_home_dir;
    while (home.size() > 1 && home.back() == '/') home.pop_back();

    const std::string expected_root = home + "/.nexus/core";
    const std::string expected_boot = expected_root + "/boot";

    if (contains_placed_build_segment(content)) {
        return refuse("service validator: service unit illegally references a placed core/app build artifact");
    }

    switch (kind) {
        case Service::launchd: {
            const std::string want_args =
                "<key>ProgramArguments</key>\n\t<array>\n\t\t<string>" + expected_boot +
                "</string>\n\t\t<string>boot</string>\n\t\t<string>" + expected_root +
                "</string>\n\t</array>";
            if (content.find("<plist version=\"1.0\">") == std::string::npos) {
                return refuse("launchd validator: missing plist header");
            }
            if (content.find("<string>" + std::string(core::boot::launchd_label) + "</string>") == std::string::npos) {
                return refuse("launchd validator: missing or mismatched Label");
            }
            if (content.find(want_args) == std::string::npos) {
                return refuse("launchd validator: ProgramArguments must point strictly at " + expected_boot +
                              " boot " + expected_root);
            }
            if (content.find("<key>RunAtLoad</key>\n\t<true/>") == std::string::npos ||
                content.find("<key>KeepAlive</key>\n\t<true/>") == std::string::npos) {
                return refuse("launchd validator: RunAtLoad and KeepAlive must both be <true/>");
            }
            return Status{};
        }
        case Service::systemd: {
            const std::string want_exec =
                "ExecStart=\"" + expected_boot + "\" boot \"" + expected_root + "\"\n";
            if (content.find("[Unit]\n") == std::string::npos ||
                content.find("[Service]\n") == std::string::npos ||
                content.find("[Install]\n") == std::string::npos) {
                return refuse("systemd validator: missing [Unit], [Service], or [Install] section");
            }
            if (content.find(want_exec) == std::string::npos) {
                return refuse("systemd validator: ExecStart must point strictly at " + expected_boot +
                              " boot " + expected_root);
            }
            if (content.find("Restart=always\n") == std::string::npos ||
                content.find("RestartSec=1\n") == std::string::npos ||
                content.find("WantedBy=default.target\n") == std::string::npos) {
                return refuse("systemd validator: missing Restart=always, RestartSec=1, or WantedBy=default.target");
            }
            return Status{};
        }
    }
    return refuse("service validator: unknown service kind");
}

Status generate_and_validate_service(
    const std::string& core_binary_path,
    Service kind,
    const std::string& home_dir,
    const std::string& output_file_path,
    std::string& out_content) {
    std::string home = home_dir;
    while (home.size() > 1 && home.back() == '/') home.pop_back();
    const std::string root_path = home + "/.nexus/core";
    const std::string boot_path = root_path + "/boot";

    const char* kind_arg = (kind == Service::launchd) ? "launchd" : "systemd";
    core::platform::Process proc;
    core::platform::SpawnOptions opts;
    opts.argv = {core_binary_path, "service", kind_arg, output_file_path, boot_path, root_path};
    opts.inherit_environment = true;
    Status ss = core::platform::Process::spawn(opts, proc);
    if (!ss.ok()) return ss;
    core::platform::ExitStatus es{};
    Status ws = proc.wait(es);
    if (!ws.ok()) return ws;
    if (es.signaled || es.code != 0) {
        return refuse("core service generator exited non-zero (" + std::to_string(es.code) + ")");
    }

    Status rs = core::platform::read_file(output_file_path, 65536, out_content);
    if (!rs.ok()) return rs;

    Status vs = validate_service_definition(kind, out_content, home);
    if (!vs.ok()) return vs;

#if defined(__APPLE__)
    if (kind == Service::launchd) {
        Status ps = run_plutil_lint(output_file_path);
        if (!ps.ok()) return ps;
    }
#endif
    return Status{};
}

}  // namespace nexus::app::cutover
