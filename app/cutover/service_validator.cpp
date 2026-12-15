#include "service_validator.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

#if defined(__APPLE__)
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

bool is_valid_service_kind(Service kind) {
    return kind == Service::launchd || kind == Service::systemd;
}

Status normalize_and_validate_home_dir(const std::string& raw, std::string& out_home) {
    out_home.clear();
    if (raw.empty() || raw[0] != '/') {
        return refuse("service validator: expected_home_dir must be an absolute path");
    }
    for (unsigned char c : raw) {
        if (c < 0x20u || c == 0x7fu || c == '<' || c == '>' || c == '&' || c == '"' || c == '\\') {
            return refuse("service validator: expected_home_dir contains forbidden control or metacharacter");
        }
    }
    std::string home = raw;
    while (home.size() > 1 && home.back() == '/') home.pop_back();
    if (home == "/") {
        return refuse("service validator: expected_home_dir must not be root '/'");
    }
    // Reject empty "//" or ".." path traversal segments.
    std::size_t pos = 1;
    while (pos <= home.size()) {
        std::size_t slash = home.find('/', pos);
        const std::size_t len = (slash == std::string::npos) ? (home.size() - pos) : (slash - pos);
        if (len == 0) {
            return refuse("service validator: expected_home_dir contains empty path segment");
        }
        const std::string seg = home.substr(pos, len);
        if (seg == "." || seg == "..") {
            return refuse("service validator: expected_home_dir must not contain '.' or '..' segments");
        }
        if (slash == std::string::npos) break;
        pos = slash + 1;
    }
    out_home = std::move(home);
    return Status{};
}

std::size_t count_occurrences(const std::string& haystack, const std::string& needle) {
    if (needle.empty()) return 0;
    std::size_t count = 0;
    std::size_t pos = 0;
    while ((pos = haystack.find(needle, pos)) != std::string::npos) {
        ++count;
        pos += needle.size();
    }
    return count;
}

bool starts_with(const std::string& s, const char* prefix) {
    const std::size_t n = std::strlen(prefix);
    return s.size() >= n && s.compare(0, n, prefix) == 0;
}

std::string trim_ascii_ws(const std::string& s) {
    std::size_t b = 0;
    while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r')) ++b;
    std::size_t e = s.size();
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r')) --e;
    return s.substr(b, e - b);
}

#if defined(__APPLE__)
Status run_plutil_lint(const std::string& plist_path) {
    const pid_t pid = ::fork();
    if (pid < 0) return Status{Code::os, errno, "fork failed for plutil"};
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
    std::string home;
    Status hs = normalize_and_validate_home_dir(expected_home_dir, home);
    if (!hs.ok()) return hs;

    const std::string expected_root = home + "/.nexus/core";
    const std::string expected_boot = expected_root + "/boot";

    if (content.find('\0') != std::string::npos) {
        return refuse("service validator: service unit contains NUL byte");
    }
    if (contains_placed_build_segment(content)) {
        return refuse("service validator: service unit illegally references a placed core/app build artifact");
    }

    switch (kind) {
        case Service::launchd: {
            if (content.find("<!--") != std::string::npos || content.find("-->") != std::string::npos) {
                return refuse("launchd validator: XML comments are not permitted in generated launchd plist");
            }
            if (content.find("<key>Program</key>") != std::string::npos) {
                return refuse("launchd validator: <key>Program</key> is forbidden; use ProgramArguments only");
            }
            const std::string want_label =
                "<key>Label</key>\n\t<string>" + std::string(core::boot::launchd_label) + "</string>";
            const std::string want_args =
                "<key>ProgramArguments</key>\n\t<array>\n\t\t<string>" + expected_boot +
                "</string>\n\t\t<string>boot</string>\n\t\t<string>" + expected_root +
                "</string>\n\t</array>";
            if (content.find("<plist version=\"1.0\">") == std::string::npos) {
                return refuse("launchd validator: missing plist header");
            }
            if (count_occurrences(content, "<key>Label</key>") != 1 ||
                content.find(want_label) == std::string::npos) {
                return refuse("launchd validator: missing, duplicate, or mismatched Label");
            }
            if (count_occurrences(content, "<key>ProgramArguments</key>") != 1 ||
                content.find(want_args) == std::string::npos) {
                return refuse("launchd validator: ProgramArguments must appear once and point strictly at " +
                              expected_boot + " boot " + expected_root);
            }
            if (count_occurrences(content, "<key>RunAtLoad</key>") != 1 ||
                count_occurrences(content, "<key>KeepAlive</key>") != 1 ||
                content.find("<key>RunAtLoad</key>\n\t<true/>") == std::string::npos ||
                content.find("<key>KeepAlive</key>\n\t<true/>") == std::string::npos) {
                return refuse("launchd validator: RunAtLoad and KeepAlive must each appear once as <true/>");
            }
            return Status{};
        }
        case Service::systemd: {
            const std::string want_exec =
                "ExecStart=\"" + expected_boot + "\" boot \"" + expected_root + "\"";
            bool saw_unit = false;
            bool saw_service = false;
            bool saw_install = false;
            std::size_t exec_start_count = 0;
            bool exec_start_matched = false;
            bool saw_restart_always = false;
            bool saw_restart_sec = false;
            bool saw_wanted_by = false;

            std::string section;
            std::istringstream iss(content);
            std::string raw_line;
            while (std::getline(iss, raw_line)) {
                const std::string line = trim_ascii_ws(raw_line);
                if (line.empty() || line[0] == '#' || line[0] == ';') {
                    continue;
                }
                if (line.front() == '[' && line.back() == ']') {
                    section = line;
                    if (section == "[Unit]") saw_unit = true;
                    else if (section == "[Service]") saw_service = true;
                    else if (section == "[Install]") saw_install = true;
                    continue;
                }
                if (section == "[Service]") {
                    if (starts_with(line, "ExecStartPre=") ||
                        starts_with(line, "ExecStartPost=") ||
                        starts_with(line, "ExecStop=") ||
                        starts_with(line, "ExecStopPost=") ||
                        starts_with(line, "ExecReload=") ||
                        starts_with(line, "ExecCondition=")) {
                        return refuse("systemd validator: unexpected Exec* hook directive in [Service]");
                    }
                    if (starts_with(line, "ExecStart=")) {
                        ++exec_start_count;
                        if (line == want_exec) {
                            exec_start_matched = true;
                        } else {
                            return refuse("systemd validator: ExecStart must point strictly at " +
                                          expected_boot + " boot " + expected_root);
                        }
                    } else if (line == "Restart=always") {
                        saw_restart_always = true;
                    } else if (line == "RestartSec=1") {
                        saw_restart_sec = true;
                    }
                } else if (section == "[Install]") {
                    if (line == "WantedBy=default.target") {
                        saw_wanted_by = true;
                    }
                }
            }
            if (!saw_unit || !saw_service || !saw_install) {
                return refuse("systemd validator: missing [Unit], [Service], or [Install] section");
            }
            if (exec_start_count != 1 || !exec_start_matched) {
                return refuse("systemd validator: ExecStart must appear once and point strictly at " +
                              expected_boot + " boot " + expected_root);
            }
            if (!saw_restart_always || !saw_restart_sec || !saw_wanted_by) {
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
    out_content.clear();
    if (core_binary_path.empty() || output_file_path.empty()) {
        return refuse("service validator: core_binary_path and output_file_path must be non-empty");
    }
    if (!is_valid_service_kind(kind)) {
        return refuse("service validator: unknown service kind");
    }
    std::string home;
    Status hs = normalize_and_validate_home_dir(home_dir, home);
    if (!hs.ok()) return hs;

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
        (void)std::remove(output_file_path.c_str());
        return refuse("core service generator exited non-zero (" + std::to_string(es.code) + ")");
    }

    std::string content;
    Status rs = core::platform::read_file(output_file_path, 65536, content);
    if (!rs.ok()) {
        (void)std::remove(output_file_path.c_str());
        return rs;
    }

    Status vs = validate_service_definition(kind, content, home);
    if (!vs.ok()) {
        (void)std::remove(output_file_path.c_str());
        return vs;
    }

#if defined(__APPLE__)
    if (kind == Service::launchd) {
        Status ps = run_plutil_lint(output_file_path);
        if (!ps.ok()) {
            (void)std::remove(output_file_path.c_str());
            return ps;
        }
    }
#endif
    out_content = std::move(content);
    return Status{};
}

}  // namespace nexus::app::cutover
