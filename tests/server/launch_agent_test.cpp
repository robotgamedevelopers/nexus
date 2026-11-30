// Unit tests of server/launch_agent.h's decisions: which launch agent runs the server for a directory, and when a start
// goes through it rather than forking. No processes, files or launchd.

#include "server/launch_agent.h"

#include <cstdio>
#include <cstdlib>

using namespace nexus::server::launch;

namespace {

int gChecks = 0;

#define CHECK(cond)                                                                                  \
    do {                                                                                             \
        ++gChecks;                                                                                   \
        if (!(cond)) {                                                                               \
            std::fprintf(stderr, "launch_agent_test FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            std::exit(1);                                                                            \
        }                                                                                            \
    } while (0)

const std::string kHome = "/Users/me";
const std::string kDir = "/Users/me/.nexus/server";

} // namespace

int main() {
    // The studio's agent as plutil converts it, and the unit `supervise unit --kind launchd` writes.
    const auto nova = readAgentJson(R"({"Label":"com.nova.service.nexus-server","KeepAlive":true,
        "ProgramArguments":["/Users/me/.local/bin/nexus-server","serve","--dir","/Users/me/.nexus/server"]})");
    CHECK(nova && nova->label == "com.nova.service.nexus-server" && nova->args.size() == 4);
    CHECK(runsServerFor(*nova, kDir, kHome));
    CHECK(runsServerFor(*nova, kDir + "/", kHome));
    CHECK(!runsServerFor(*nova, "/tmp/other", kHome));

    const auto own = readAgentJson(R"({"Label":"com.robotgamedevelopers.nexus-server",
        "ProgramArguments":["/Users/me/.nexus/server/current/bin/nexus-server","supervise","--launchd","--dir",
        "/Users/me/.nexus/server"]})");
    CHECK(own && runsServerFor(*own, kDir, kHome));
    // A `supervise` job resumes an interrupted handover once the handover lock is free, so a handover hands it the
    // lock (server/handover.h StartReply::Delegated); a `serve` job just serves.
    CHECK(supervises(*own) && !supervises(*nova));

    // The one program with the server word, as `supervise unit --kind launchd` writes it now (launch_mode.h): the
    // application's executable, or bin/nexus; and the compatibility name with the word after it.
    const auto app = readAgentJson(R"({"Label":"com.robotgamedevelopers.nexus-server",
        "ProgramArguments":["/Users/me/.nexus/server/current/Nexus.app/Contents/MacOS/Nexus","server","supervise",
        "--launchd","--dir","/Users/me/.nexus/server"]})");
    CHECK(app && runsServerFor(*app, kDir, kHome) && supervises(*app) && !runsServerFor(*app, "/tmp/other", kHome));
    const auto binNexus = readAgentJson(R"({"Label":"x.bin","ProgramArguments":["/srv/current/bin/nexus","server",
        "serve","--dir","/Users/me/.nexus/server"]})");
    CHECK(binNexus && runsServerFor(*binNexus, kDir, kHome) && !supervises(*binNexus));
    const auto compatWord = readAgentJson(R"({"Label":"x.cw","ProgramArguments":["/bin/nexus-server","server",
        "supervise"]})");
    CHECK(compatWord && runsServerFor(*compatWord, kDir, kHome) && supervises(*compatWord));
    // The window (no server word), the server word with no verb, and another program with the word: not the server.
    const auto window = readAgentJson(R"({"Label":"x.win",
        "ProgramArguments":["/Users/me/Applications/Nexus.app/Contents/MacOS/Nexus"]})");
    CHECK(window && !runsServerFor(*window, kDir, kHome));
    const auto wordOnly = readAgentJson(R"({"Label":"x.wo","ProgramArguments":["/srv/bin/nexus","server"]})");
    CHECK(wordOnly && !runsServerFor(*wordOnly, kDir, kHome) && !supervises(*wordOnly));
    const auto other = readAgentJson(R"({"Label":"x.other","ProgramArguments":["/usr/bin/other","server","serve"]})");
    CHECK(other && !runsServerFor(*other, kDir, kHome));

    // No --dir: the default directory under the home.
    const auto bare = readAgentJson(R"({"Label":"x.bare","ProgramArguments":["/opt/nexus-server","serve"]})");
    CHECK(bare && runsServerFor(*bare, kDir, kHome) && !runsServerFor(*bare, "/srv/nexus", kHome));

    // Program alone, or Program naming what runs over ProgramArguments[0].
    const auto program = readAgentJson(R"({"Label":"x.prog","Program":"/bin/nexus-server",
        "ProgramArguments":["argv0","serve","--dir","/Users/me/.nexus/server"]})");
    CHECK(program && program->args[0] == "/bin/nexus-server" && runsServerFor(*program, kDir, kHome));
    const auto lone = readAgentJson(R"({"Label":"x.lone","Program":"/bin/nexus-server"})");
    CHECK(lone && !runsServerFor(*lone, kDir, kHome));   // no verb: not a server

    // Not the server: other programs, other verbs, the window.
    const auto client = readAgentJson(R"({"Label":"com.robotgamedevelopers.nexus-client",
        "ProgramArguments":["/Applications/nexus.app/Contents/MacOS/nexus","--overlay"]})");
    CHECK(client && !runsServerFor(*client, kDir, kHome));
    const auto stopper = readAgentJson(R"({"Label":"x.stop","ProgramArguments":["/bin/nexus-server","stop"]})");
    CHECK(stopper && !runsServerFor(*stopper, kDir, kHome));
    const auto lookalike = readAgentJson(R"({"Label":"x.look","ProgramArguments":["/bin/nexus-server-old","serve"]})");
    CHECK(lookalike && !runsServerFor(*lookalike, kDir, kHome));

    // Texts that are not an agent.
    CHECK(!readAgentJson("not json"));
    CHECK(!readAgentJson("[]"));
    CHECK(!readAgentJson(R"({"ProgramArguments":["/bin/nexus-server","serve"]})"));
    CHECK(!readAgentJson(R"({"Label":"x"})"));
    CHECK(!readAgentJson(R"({"Label":"x","ProgramArguments":["/bin/nexus-server",7]})"));
    CHECK(!readAgentJson(R"({"Label":7,"ProgramArguments":["/bin/nexus-server","serve"]})"));

    // The agent for the directory: the first by label when several run it, none when none does.
    CHECK(agentFor({*client, *nova, *own}, kDir, kHome) == std::optional<std::string>("com.nova.service.nexus-server"));
    CHECK(agentFor({*own}, kDir, kHome) == std::optional<std::string>("com.robotgamedevelopers.nexus-server"));
    CHECK(!agentFor({*client, *stopper}, kDir, kHome));
    CHECK(!agentFor({}, kDir, kHome));

    CHECK(serviceTarget(501, "com.nova.service.nexus-server") == "gui/501/com.nova.service.nexus-server");

    // Through the agent: found, loaded, and this process is not its job. Its job (a supervisor launchd runs) and a
    // machine where the agent is not loaded (no gui login) fork the server themselves.
    const std::optional<std::string> label = "com.nova.service.nexus-server";
    CHECK(throughAgent(label, true, ""));
    CHECK(throughAgent(label, true, "application.com.apple.Terminal.123"));
    CHECK(!throughAgent(label, true, "com.nova.service.nexus-server"));
    CHECK(!throughAgent(label, false, ""));
    CHECK(!throughAgent(std::nullopt, true, ""));

    // A disabled seam (not macOS, no home) looks for no agent and runs nothing.
    Seam off;
    off.agentsDir = "/nonexistent";
    CHECK(!Launcher(off).agentToStart(kDir, kHome));

    std::printf("launch_agent_test: %d checks passed\n", gChecks);
    return 0;
}
