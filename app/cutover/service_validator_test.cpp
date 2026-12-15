#include "service_validator.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

#include "core/boot/boot.h"

namespace {

int g_checks = 0;
int g_fails = 0;

void check(bool cond, const char* expr, int line) {
    ++g_checks;
    if (!cond) {
        ++g_fails;
        std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", line, expr);
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

using nexus::app::cutover::generate_and_validate_service;
using nexus::app::cutover::validate_service_definition;
using nexus::core::boot::Service;

std::string valid_systemd(const std::string& home) {
    const std::string root = home + "/.nexus/core";
    const std::string boot = root + "/boot";
    return "[Unit]\nDescription=nexus core (the launcher)\nStartLimitIntervalSec=0\n\n"
           "[Service]\nExecStart=\"" + boot + "\" boot \"" + root + "\"\n"
           "Restart=always\nRestartSec=1\n\n"
           "[Install]\nWantedBy=default.target\n";
}

std::string valid_launchd(const std::string& home) {
    const std::string root = home + "/.nexus/core";
    const std::string boot = root + "/boot";
    return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
           "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
           "<plist version=\"1.0\">\n<dict>\n"
           "\t<key>Label</key>\n\t<string>" + std::string(nexus::core::boot::launchd_label) + "</string>\n"
           "\t<key>ProgramArguments</key>\n\t<array>\n"
           "\t\t<string>" + boot + "</string>\n"
           "\t\t<string>boot</string>\n"
           "\t\t<string>" + root + "</string>\n"
           "\t</array>\n"
           "\t<key>RunAtLoad</key>\n\t<true/>\n"
           "\t<key>KeepAlive</key>\n\t<true/>\n"
           "\t<key>StandardOutPath</key>\n\t<string>" + root + "/boot.log</string>\n"
           "\t<key>StandardErrorPath</key>\n\t<string>" + root + "/boot.log</string>\n"
           "</dict>\n</plist>\n";
}

}  // namespace

int main() {
    const std::string home = "/home/tester";

    // 1. Valid systemd and launchd definitions pass
    CHECK(validate_service_definition(Service::systemd, valid_systemd(home), home).ok());
    CHECK(validate_service_definition(Service::systemd, valid_systemd(home), home + "/").ok());
    CHECK(validate_service_definition(Service::launchd, valid_launchd(home), home).ok());

    // 2. Reject path traversal, root '/', empty segments, control chars, and XML/systemd metacharacters in home_dir
    CHECK(!validate_service_definition(Service::systemd, valid_systemd(home), "/").ok());
    CHECK(!validate_service_definition(Service::systemd, valid_systemd(home), "/home/../etc").ok());
    CHECK(!validate_service_definition(Service::systemd, valid_systemd(home), "/home//tester").ok());
    CHECK(!validate_service_definition(Service::systemd, valid_systemd(home), "/home/test\"er").ok());
    CHECK(!validate_service_definition(Service::launchd, valid_launchd(home), "/home/test<er").ok());
    CHECK(!validate_service_definition(Service::systemd, valid_systemd(home), "/home/test\ner").ok());

    // 3. Reject systemd commented ExecStart + real evil ExecStart (previously bypassed content.find!)
    {
        const std::string root = home + "/.nexus/core";
        const std::string boot = root + "/boot";
        const std::string spoofed =
            "[Unit]\nDescription=spoof\n[Service]\n"
            "# ExecStart=\"" + boot + "\" boot \"" + root + "\"\n"
            "ExecStart=/bin/sh -c evil\n"
            "Restart=always\nRestartSec=1\n"
            "[Install]\nWantedBy=default.target\n";
        CHECK(!validate_service_definition(Service::systemd, spoofed, home).ok());
    }

    // 4. Reject duplicate ExecStart or injected ExecStartPre/ExecStartPost/ExecStop hooks
    {
        const std::string dup = valid_systemd(home) + "[Service]\nExecStart=/bin/evil\n";
        CHECK(!validate_service_definition(Service::systemd, dup, home).ok());

        const std::string pre =
            "[Unit]\n[Service]\nExecStartPre=/bin/evil\n"
            "ExecStart=\"" + home + "/.nexus/core/boot\" boot \"" + home + "/.nexus/core\"\n"
            "Restart=always\nRestartSec=1\n[Install]\nWantedBy=default.target\n";
        CHECK(!validate_service_definition(Service::systemd, pre, home).ok());
    }

    // 5. Reject launchd XML comments, <key>Program</key>, and duplicate ProgramArguments
    {
        const std::string with_comment = "<!-- comment -->\n" + valid_launchd(home);
        CHECK(!validate_service_definition(Service::launchd, with_comment, home).ok());

        std::string with_prog = valid_launchd(home);
        const std::size_t pos = with_prog.find("</dict>");
        with_prog.insert(pos, "\t<key>Program</key>\n\t<string>/bin/evil</string>\n");
        CHECK(!validate_service_definition(Service::launchd, with_prog, home).ok());

        std::string dup_args = valid_launchd(home);
        const std::size_t pos2 = dup_args.find("</dict>");
        dup_args.insert(pos2, "\t<key>ProgramArguments</key>\n\t<array><string>/bin/evil</string></array>\n");
        CHECK(!validate_service_definition(Service::launchd, dup_args, home).ok());
    }

    // 6. Reject NUL bytes in content
    {
        std::string nul_unit = valid_systemd(home);
        nul_unit.push_back('\0');
        CHECK(!validate_service_definition(Service::systemd, nul_unit, home).ok());
    }

    // 7. generate_and_validate_service rejects bad home_dir / empty args BEFORE spawning and clears out_content
    {
        std::string content = "stale-previous-content";
        const auto s1 = generate_and_validate_service("/nonexistent-bin", Service::systemd, "/home/../etc",
                                                      "/tmp/never-created.service", content);
        CHECK(!s1.ok());
        CHECK(content.empty());

        content = "stale-previous-content";
        const auto s2 = generate_and_validate_service("", Service::systemd, home, "/tmp/never.service", content);
        CHECK(!s2.ok());
        CHECK(content.empty());
    }

    std::printf("nexus_cutover_unit_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails == 0 ? 0 : 1;
}
