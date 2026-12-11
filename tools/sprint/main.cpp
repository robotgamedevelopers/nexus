// nexus-sprint: standalone C++17 host helper for nova-sprint verbs and rehook.
#include "sprint.hpp"

#include <cstdio>
#include <iostream>
#include <signal.h>
#include <string>
#include <vector>

namespace {

int main_rehook(const std::string& ai, const std::string& services_file) {
    if (services_file.empty() || services_file[0] != '/') {
        std::cerr << "expected rehook, the AI's name and the server's services.json (an absolute path)\n";
        return 2;
    }
    std::string data, err;
    if (!nexus::sprint_tool::read_services(services_file, data, err)) {
        std::cerr << "the server's services file cannot be read: " << err << "\n";
        return 2;
    }
    nexus::sprint_tool::Launcher l;
    if (!nexus::sprint_tool::sprint_launcher(data, l, err)) {
        std::cerr << err << "\n";
        return 2;
    }
    auto runner = [](const nexus::sprint_tool::RunSpec& spec, nexus::sprint_tool::Result& r, std::string& rerr) {
        return nexus::sprint_tool::exec_run(spec, r, rerr, [](const std::string& line) {
            std::fwrite(line.data(), 1, line.size(), stderr);
        });
    };
    nexus::sprint_tool::Result r;
    if (!nexus::sprint_tool::rehook_sprint(ai, l, runner, r, err)) {
        std::cerr << err << "\n";
        return 2;
    }
    std::fwrite(r.output.data(), 1, r.output.size(), stdout);
    return r.code;
}

}  // namespace

int main(int argc, char** argv) {
    ::signal(SIGPIPE, SIG_IGN);
    if (argc == 4 && std::string(argv[1]) == "rehook") {
        return main_rehook(argv[2], argv[3]);
    }
    if (argc < 2 || std::string(argv[1]) != "mcp-call") {
        std::cerr << "expected mcp-call, [--admin], the calling AI's name, the server's services.json and the AI's directory; "
                     "or rehook, the AI's name and the server's services.json\n";
        return 2;
    }
    std::vector<std::string> rest;
    for (int i = 2; i < argc; ++i) rest.emplace_back(argv[i]);

    nexus::sprint_tool::Caller who;
    std::string services_file, err;
    if (!nexus::sprint_tool::parse_context(rest, who, services_file, err)) {
        std::cerr << err << "\n";
        return 2;
    }
    std::string data;
    if (!nexus::sprint_tool::read_services(services_file, data, err)) {
        std::cerr << "the server's services file cannot be read: " << err << "\n";
        return 2;
    }
    nexus::sprint_tool::Launcher l;
    if (!nexus::sprint_tool::sprint_launcher(data, l, err)) {
        std::cerr << err << "\n";
        return 2;
    }

    std::string req_body;
    char buf[4096];
    while (req_body.size() <= nexus::sprint_tool::kMaxRequest) {
        const std::size_t n = std::fread(buf, 1, sizeof(buf), stdin);
        if (n == 0) break;
        req_body.append(buf, n);
    }

    auto runner = [](const nexus::sprint_tool::RunSpec& spec, nexus::sprint_tool::Result& r, std::string& rerr) {
        return nexus::sprint_tool::exec_run(spec, r, rerr, [](const std::string& line) {
            std::fwrite(line.data(), 1, line.size(), stderr);
        });
    };
    nexus::sprint_tool::Result r;
    if (!nexus::sprint_tool::call_sprint(who, req_body, l, runner, r, err)) {
        std::cerr << err << "\n";
        return 2;
    }
    const std::string out = nexus::sprint_tool::cap_output(r.output, r.total_output_bytes);
    if (r.code != 0) {
        std::fwrite(out.data(), 1, out.size(), stderr);
        std::cerr << "\nnova-sprint exited " << r.code << "\n";
        return r.code;
    }
    std::fwrite(out.data(), 1, out.size(), stdout);
    return 0;
}
