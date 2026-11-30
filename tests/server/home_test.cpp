// Unit tests of nexus-server's home and config (src/server/home.h): the home under HOME, no HOME, and the server's
// config over the settings files' parsing, whose own lines are tested with the window's code
// (tests/window/test_config.cpp). Logic only: the files' text is a string, and HOME is an argument.

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "server/home.h"

namespace {

using namespace nexus;
using namespace nexus::server;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

bool has(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

void home() {
    std::string resolved;
    std::string top;
    std::string dir;
    std::string why;
    CHECK(serverHome("/home/me", &resolved, &top, &dir, &why));
    CHECK(resolved == "/home/me" && top == "/home/me/.nexus" && dir == "/home/me/.nexus/server");
    CHECK(serverHome("/home/me//", &resolved, &top, &dir, &why));
    CHECK(resolved == "/home/me" && top == "/home/me/.nexus" && dir == "/home/me/.nexus/server");
    CHECK(serverHome("/", &resolved, &top, &dir, &why));
    CHECK(resolved == "/" && top == "/.nexus" && dir == "/.nexus/server");
    CHECK(!serverHome(nullptr, &resolved, &top, &dir, &why) && has(why, "HOME is not set"));
    why.clear();
    CHECK(!serverHome("", &resolved, &top, &dir, &why) && has(why, "HOME is not set"));
}

void serverConfig() {
    std::vector<std::string> warnings;
    std::string why;
    ServerSettings s;
    // None is fine, an unknown key a warning, a malformed line an error.
    CHECK(readServerConfig("# nothing yet\n", "/s/config", &s, &warnings, &why) && warnings.empty() && why.empty());
    CHECK(s.machine.empty() && s.busLauncher.empty());
    CHECK(readServerConfig("bus-launcher /opt/nexus local/bin/bus\n", "/s/config", &s, &warnings, &why));
    CHECK(s.busLauncher == "/opt/nexus local/bin/bus");
    for (const auto* invalid : {"bus", "~/bus", "/", "/bin/", "/apps/../bin/bus", "/bin/./bus", "/bin/\tbus"}) {
        CHECK(!readServerConfig("bus-launcher " + std::string(invalid) + "\n", "/s/config", &s, &warnings, &why));
        CHECK(s.busLauncher.empty() && has(why, "absolute executable path"));
    }
    CHECK(readServerConfig("port 9\n", "/s/config", &s, &warnings, &why));
    CHECK(warnings.size() == 1 && has(warnings[0], "/s/config line 1:"));
    CHECK(!readServerConfig("\nport\n", "/s/config", &s, &warnings, &why));   // malformed, whatever the key: an error
    CHECK(warnings.empty() && has(why, "/s/config line 2:") && has(why, "no value"));
    CHECK(!readServerConfig("machine a\nmachine b\n", "/s/config", &s, &warnings, &why));
    CHECK(has(why, "/s/config line 2:") && has(why, "set again"));
    // machine: this machine's name in the fleet, a host name.
    CHECK(readServerConfig("machine studio\n", "/s/config", &s, &warnings, &why) && s.machine == "studio");
    CHECK(!readServerConfig("machine me@studio\n", "/s/config", &s, &warnings, &why) && has(why, "not a host name"));
    CHECK(s.machine.empty());

    // dashboard: none by default; one line each, `<url> <name>`, kept in order, the name the rest of the line.
    CHECK(readServerConfig("machine studio\n", "/s/config", &s, &warnings, &why) && s.dashboards.empty());
    CHECK(readServerConfig("dashboard http://100.64.0.10:8080/ Dashboard\n", "/s/config", &s, &warnings, &why));
    CHECK((warnings.empty() && s.dashboards == std::vector<sync::Dashboard>{{"Dashboard", "http://100.64.0.10:8080/"}}));
    CHECK(readServerConfig("dashboard https://b.example/x Build farm\n# a note\ndashboard http://a:1/ Dashboard\n"
                           "dashboard http://c:2/  Third  one \n", "/s/config", &s, &warnings, &why));
    CHECK(s.dashboards == (std::vector<sync::Dashboard>{{"Build farm", "https://b.example/x"},
                              {"Dashboard", "http://a:1/"}, {"Third  one", "http://c:2/"}}));
    // Each bad line is an error naming its line, and the good lines stand.
    CHECK(!readServerConfig("dashboard http://a:1/\n", "/s/config", &s, &warnings, &why));
    CHECK(has(why, "/s/config line 1:") && has(why, "dashboard <url> <name>") && s.dashboards.empty());
    CHECK(!readServerConfig("dashboard ftp://a/ A\ndashboard http://b:1/ B\n", "/s/config", &s, &warnings, &why));
    CHECK(has(why, "line 1:") && has(why, "not http:// or https://"));
    CHECK((s.dashboards == std::vector<sync::Dashboard>{{"B", "http://b:1/"}}));
    CHECK(!readServerConfig("dashboard http:// A\n", "/s/config", &s, &warnings, &why) && has(why, "no host"));
    CHECK(!readServerConfig("dashboard http://a:1/ A\ndashboard http://b:1/ A\n", "/s/config", &s, &warnings, &why));
    CHECK(has(why, "line 2:") && has(why, "given twice") && s.dashboards.size() == 1);
    CHECK(!readServerConfig("dashboard http://a:1/ " + std::string(sync::kDashboardNameMax + 1, 'n') + "\n",
        "/s/config", &s, &warnings, &why) && has(why, "1 to 64 bytes"));
    CHECK(!readServerConfig("dashboard http://a:1/ A\x01" "B\n", "/s/config", &s, &warnings, &why));
    CHECK(has(why, "control character"));
    CHECK(!readServerConfig("dashboard http://a/" + std::string(sync::kDashboardUrlMax, 'x') + " A\n", "/s/config", &s,
        &warnings, &why) && has(why, "longer than"));
    std::string many;
    for (std::size_t i = 0; i <= sync::kDashboardsMax; ++i)
        many += "dashboard http://h:1/ D" + std::to_string(i) + "\n";
    CHECK(!readServerConfig(many, "/s/config", &s, &warnings, &why) && has(why, "more than 16 dashboards"));
    CHECK(s.dashboards.size() == sync::kDashboardsMax);

    // The server's machine: the config's, else the host name cut short; none when gethostname failed. An instance's
    // machine matches it in any case, and never an empty one.
    CHECK(serverMachine("studio", "Mac-Studio-2.local") == "studio");
    CHECK(serverMachine("", "Mac-Studio.local") == "Mac-Studio");
    CHECK(serverMachine("", "").empty());
    CHECK(sameMachine("studio", "studio") && sameMachine("Studio", "STUDIO"));
    CHECK(!sameMachine("studio", "studio-2") && !sameMachine("", "") && !sameMachine("studio", ""));
    // The full host name matches too, in any case: an instance may name `studio.local` or `studio`.
    CHECK(sameMachine("studio.local", "studio", "studio.local"));
    CHECK(sameMachine("Studio.Local", "studio", "studio.local"));
    CHECK(sameMachine("studio", "studio", "studio.local") && !sameMachine("studio.lan", "studio", "studio.local"));
    CHECK(!sameMachine("studio.local", "studio") && !sameMachine("", "studio", "") && !sameMachine("x", "", ""));

    // The logins: under HOME, whatever --dir says.
    CHECK(accountsDir("/h") == "/h/.nexus/server/accounts" && accountsDir("/h//") == "/h/.nexus/server/accounts");

    // The sandbox's tools: beside the server, from its own path only; nothing from a path that is not absolute.
    CHECK(sandboxBinOf("/opt/nexus/build/nexus-server") == "/opt/nexus/build/sandbox");
    CHECK(sandboxBinOf("/nexus-server") == "/sandbox");
    CHECK(sandboxBinOf("").empty() && sandboxBinOf("nexus-server").empty() && sandboxBinOf("build/nexus-server").empty());
    CHECK(sandboxBinOf("/opt/nexus/build/").empty());
    CHECK(std::string(kSandboxBinVariable) == "NEXUS_SANDBOX_BIN");
}

// A 64-bit Mach-O header and its load commands, little-endian: `uuidAt` puts LC_UUID (with `uuid`) after that many
// other commands; a negative one leaves it out.
std::string machO(int uuidAt, const std::string& uuid, int others = 2) {
    std::string out;
    const auto put = [&out](std::uint32_t v) {
        for (int i = 0; i < 4; ++i) out.push_back(char((v >> (8 * i)) & 0xff));
    };
    std::string cmds;
    std::uint32_t n = 0;
    const auto other = [&] {
        std::string c;
        for (std::uint32_t v : {0x19u, 72u}) for (int i = 0; i < 4; ++i) c.push_back(char((v >> (8 * i)) & 0xff));
        c.append(64, 'x');
        cmds += c;
        ++n;
    };
    for (int i = 0; i < others; ++i) {
        if (i == uuidAt) {
            for (std::uint32_t v : {0x1bu, 24u}) for (int k = 0; k < 4; ++k) cmds.push_back(char((v >> (8 * k)) & 0xff));
            cmds += uuid;
            ++n;
        }
        other();
    }
    if (uuidAt >= others) {
        for (std::uint32_t v : {0x1bu, 24u}) for (int k = 0; k < 4; ++k) cmds.push_back(char((v >> (8 * k)) & 0xff));
        cmds += uuid;
        ++n;
    }
    for (std::uint32_t v : {0xfeedfacfu, 0x0100000cu, 0u, 2u, n, std::uint32_t(cmds.size()), 0u, 0u}) put(v);
    return out + cmds;
}

void serverBundle() {
    // The bundle's copy beside bin/nexus-server, and nothing for any other path: the copy itself never re-enters.
    const std::string bin = "/Users/me/.nexus/server/builds/ab12/bin/nexus-server";
    const std::string copy = "/Users/me/.nexus/server/builds/ab12/bin/nexus-server.app/Contents/MacOS/nexus-server";
    CHECK(serverBundleProgramOf(bin) == copy);
    CHECK(serverBundleProgramOf(copy).empty());
    CHECK(serverBundleProgramOf("/opt/nexus/build/nexus-server").empty());
    CHECK(serverBundleProgramOf("bin/nexus-server").empty() && serverBundleProgramOf("").empty());
    CHECK(serverBundleProgramOf("/bin/nexus-server") == "/bin/nexus-server.app/Contents/MacOS/nexus-server");
    CHECK(serverBundleProgramOf("/x/bin/nexus-server-leaky").empty());

    // LC_UUID wherever it is among the load commands; none without it, from a cut or malformed image, or another magic.
    const std::string a = "0123456789abcdef";
    const std::string b = "fedcba9876543210";
    CHECK(machOUuid(machO(0, a)) == a && machOUuid(machO(1, a)) == a && machOUuid(machO(2, a)) == a);
    CHECK(machOUuid(machO(-1, a)).empty());
    const std::string whole = machO(2, a);
    CHECK(machOUuid(whole.substr(0, whole.size() - 1)).empty());
    CHECK(machOUuid(whole.substr(0, 31)).empty() && machOUuid("").empty());
    std::string wrongMagic = whole;
    wrongMagic[0] = char(0xce);
    CHECK(machOUuid(wrongMagic).empty());
    std::string zeroSize = whole;
    for (int i = 0; i < 4; ++i) zeroSize[32 + 4 + i] = 0;     // the first command's cmdsize: 0 would loop for ever
    CHECK(machOUuid(zeroSize).empty());

    // Entered only from bin/nexus-server, and only for a copy of the same link.
    CHECK(entersServerBundle(bin, a, a));
    CHECK(!entersServerBundle(bin, a, b) && !entersServerBundle(bin, "", "") && !entersServerBundle(bin, a, ""));
    CHECK(!entersServerBundle(copy, a, a) && !entersServerBundle("/opt/nexus/build/nexus-server", a, a));
    CHECK(std::string(kServerBundleProgram) == "nexus-server.app/Contents/MacOS/nexus-server");
}

} // namespace

int main() {
    home();
    serverConfig();
    serverBundle();
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("home_test: all checks passed\n");
    return 0;
}
