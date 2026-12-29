// Unit test, row 1.16 part 2 (t-sp-instructions): app/drivers/startup_text.h against v1.0.80's own tests of the same
// text (drivers/rpc/test_ai_dirs.py StartupText; policy/test_policy.py, the AGENTS.md block;
// tests/driver/agents_md_cases.json). Files only under its own working directory; no clock, sockets or processes.
#include "../startup_text.h"
#include "../json.h"
#include "../memory_loader.h"
#include "../pq_sign.h"
#include "../registry_definition.h"
#include "../wall_spec.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace fs = std::filesystem;
namespace drv = nexus::app::drivers;

namespace {

int g_checks = 0;
int g_fails = 0;

void check(bool cond, const char* expr, int line) {
    ++g_checks;
    if (!cond) {
        ++g_fails;
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
    }
}
#define CHECK(x) check(static_cast<bool>(x), #x, __LINE__)

void write_file(const fs::path& p, const std::string& data) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << data;
}

bool contains(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

#if !defined(_WIN32)
// What an AI can write it can replace with a link: its memory is opened with none followed there, whatever the spelling.
void own_memory(const fs::path& root) {
    std::error_code ec;
    const fs::path home = root / "own-home", mine = home / "working-memory", theirs = root / "theirs/working-memory";
    fs::create_directories(mine, ec);
    fs::create_directories(theirs, ec);
    write_file(mine / "MEMORY.md", "mine\n");
    write_file(theirs / "MEMORY.md", "SECRET\n");
    fs::create_directory_symlink(root, root / "alias", ec);                 // the person's own link, above every home
    fs::create_directory_symlink("own-home", root / "own-alias", ec);
    const std::vector<std::string> written = {(root / "gone").string(), home.string()};
    drv::OwnMemory m;
    const auto opens = [&](const fs::path& memory, const std::vector<std::string>& dirs) {
        const bool ok = drv::open_own_memory(dirs, memory.string(), m).is_ok();
        CHECK(ok == (m.fd >= 0));
        return ok;
    };
    const auto text = [&]() {
        const std::string t = drv::memory_text(mine.string(), true, drv::kMemoryIndexCap, m.fd);
        ::close(m.fd);
        return t;
    };
    CHECK(opens(theirs, written) && !m.inside && contains(text(), "SECRET"));   // outside: any place the person names
    CHECK(opens(root / "alias/theirs/working-memory", written) && !m.inside && contains(text(), "SECRET"));
    for (const fs::path& spelled : {mine, root / "alias/own-home/working-memory", root / "alias/own-alias/working-memory",
                                    root / "own-alias/working-memory", root / "theirs/../own-home/./working-memory/"}) {
        CHECK(opens(spelled, written) && m.inside && contains(text(), "mine"));
    }
    CHECK(opens(mine, {(root / "alias/own-home").string()}) && m.inside && contains(text(), "mine"));
    CHECK(!opens(home / "none", written));
    CHECK(!opens(mine / "MEMORY.md", written));

    // Swapped for a link once it is open: what was opened is what is read.
    CHECK(opens(mine, written));
    fs::rename(mine, home / "aside", ec);
    fs::create_directory_symlink(theirs, mine, ec);
    const std::string read = text();
    CHECK(contains(read, "mine") && !contains(read, "SECRET"));
    CHECK(!opens(mine, written) && !opens(root / "alias/own-home/working-memory", written));
    CHECK(!opens(mine, {}));                                                // in the last place, in nobody's home too
    fs::remove(mine, ec);
    fs::create_directory_symlink(theirs.parent_path(), home / "notes", ec);
    CHECK(!opens(home / "notes/working-memory", written));
    CHECK(!opens(root / "own-alias/notes/working-memory", written));
    fs::create_directory_symlink("loop", root / "loop", ec);
    CHECK(!opens(root / "loop/working-memory", written));
}

// test_ai_dirs.py StartupText, case by case, and the whole text byte for byte where it is fixed.
void memory_text_as_v1(const fs::path& root) {
    const fs::path own = root / "me" / ".nexus/server/ais/stella/memory";
    fs::create_directories(own);
    const std::string dir = own.string();

    // No index yet: says so and how to keep one; the whole text, byte for byte.
    std::string text = drv::memory_text(dir, true);
    CHECK(text == "\n\nYour memory is the directory " + dir +
                      ". It is yours: the same on every account you run on and in every conversation, and nexus keeps "
                      "no other copy. Read and write it by its full path with your shell and file tools; keep its "
                      "index in MEMORY.md there, one line per note, and it is given to you here at the start of "
                      "every conversation. It has no MEMORY.md yet.");

    // The index carried whole when it fits.
    write_file(own / "MEMORY.md", "- [one](one.md) the first\n- [two](two.md) the second\n");
    text = drv::memory_text(dir, true);
    const std::string tail = "as it stood when this conversation began:\n\n- [one](one.md) the first\n- [two](two.md) the second";
    CHECK(text.size() >= tail.size() && text.compare(text.size() - tail.size(), tail.size(), tail) == 0);
    CHECK(!contains(text, "cut"));

    // A long index is cut at a line end and says where the rest is.
    std::string all;
    for (int n = 0; n < 1000; ++n) {
        char head[32];
        std::snprintf(head, sizeof head, "- note %04d ", n);
        all += std::string(head) + std::string(40, 'x') + "\n";
    }
    write_file(own / "MEMORY.md", all);
    text = drv::memory_text(dir, true, drv::kMemoryIndexCap);
    const auto began = text.find("began:\n\n");
    const auto cut = text.find("\n\n[MEMORY.md was cut");
    CHECK(began != std::string::npos && cut != std::string::npos);
    if (began != std::string::npos && cut != std::string::npos) {
        const std::string shown = text.substr(began + 8, cut - began - 8);
        CHECK(shown.size() + 1 <= drv::kMemoryIndexCap);
        CHECK(all.rfind(shown + "\n", 0) == 0);
        CHECK(contains(text, "[MEMORY.md was cut here at " + std::to_string(shown.size() + 1) + " of its " +
                                 std::to_string(all.size()) + " bytes; read the rest in " + dir + "/MEMORY.md.]"));
    }

    // A link is never read through; a binary index is not shown.
    fs::remove(own / "MEMORY.md");
    write_file(root / "me" / "secret", "never shown\n");
    fs::create_symlink(root / "me" / "secret", own / "MEMORY.md");
    text = drv::memory_text(dir, true);
    CHECK(!contains(text, "never shown") && contains(text, "It has no MEMORY.md yet."));
    fs::remove(own / "MEMORY.md");
    write_file(own / "MEMORY.md", std::string("a\0b\n", 4));
    CHECK(contains(drv::memory_text(dir, true), "Its MEMORY.md is not text, so it is not shown."));

    // With no tool that reaches it, the index is all the AI has.
    text = drv::memory_text(dir, false);
    CHECK(contains(text, "No tool of yours reaches it in this conversation, so its index below is all of it you have."));
    CHECK(!contains(text, "Read and write it"));

    // Who reaches it (driver.py:1652).
    CHECK(drv::memory_reachable(drv::Harness::Codex, false, false));
    CHECK(drv::memory_reachable(drv::Harness::Grok, true, false));
    CHECK(drv::memory_reachable(drv::Harness::Muse, false, true));
    CHECK(!drv::memory_reachable(drv::Harness::Antigravity, false, false));
}

// test_policy.py test_an_agents_md_that_cannot_be_given_is_named_never_read_through, and the block's marks.
void agents_block_as_v1(const fs::path& root) {
    const fs::path project = root / "project";
    fs::create_directories(project);
    const std::string p = project.string();
    CHECK(drv::kProjectAgentsBegin == "<<< nexus: the project's AGENTS.md >>>");
    CHECK(drv::kProjectAgentsEnd == "<<< nexus: end of the project's AGENTS.md >>>");

    // Absent: nothing is added.
    CHECK(drv::project_agents_block(p, 100000).empty());

    // Present: the block, byte for byte.
    write_file(project / "AGENTS.md", "NEVER-SAY-FRIEND-RULE\n");
    const std::string expected = "\n\n<<< nexus: the project's AGENTS.md >>>\nThe project's rules, from " + p +
                                 "/AGENTS.md:\n\nNEVER-SAY-FRIEND-RULE\n\n<<< nexus: end of the project's AGENTS.md >>>\n";
    CHECK(drv::project_agents_block(p, 100000) == expected);

    // A second name for the same configuration file is refused even within the same project.
    const fs::path second_name = project / "agents-copy.md";
    fs::create_hard_link(project / "AGENTS.md", second_name);
    const std::string linked_block = drv::project_agents_block(p, 100000);
    CHECK(contains(linked_block, p + "/AGENTS.md was not read: it must be a regular file with one link."));
    CHECK(!contains(linked_block, "NEVER-SAY-FRIEND-RULE"));
    CHECK(fs::remove(second_name));
    CHECK(drv::project_agents_block(p, 100000) == expected);
    fs::remove(project / "AGENTS.md");

    // A link, a hard link, a folder: named, never read through.
    write_file(root / "secret", "TOKEN-VALUE\n");
    fs::create_symlink(root / "secret", project / "AGENTS.md");
    std::string block = drv::project_agents_block(p, 100000);
    CHECK(!contains(block, "TOKEN-VALUE") && contains(block, p + "/AGENTS.md was not read ("));
    CHECK(contains(block, "): it must be a regular file, not a link."));
    fs::remove(project / "AGENTS.md");
    fs::create_hard_link(root / "secret", project / "AGENTS.md");
    block = drv::project_agents_block(p, 100000);
    CHECK(!contains(block, "TOKEN-VALUE") &&
          contains(block, p + "/AGENTS.md was not read: it must be a regular file with one link."));
    fs::remove(project / "AGENTS.md");
    fs::create_directory(project / "AGENTS.md");
    block = drv::project_agents_block(p, 100000);
    CHECK(contains(block, p + "/AGENTS.md was not read: it must be a regular file with one link."));
    fs::remove(project / "AGENTS.md");

    // Past the cap: named with its size, never cut.
    write_file(project / "AGENTS.md", std::string(drv::kMaxProjectAgents + 1, 'x'));
    block = drv::project_agents_block(p, drv::kMaxStartupContext);
    CHECK(contains(block, p + "/AGENTS.md is too large to give here whole (" +
                              std::to_string(drv::kMaxProjectAgents + 1) +
                              " bytes): read it there, with your file tools, before working in the project."));
    CHECK(!contains(block, "xxxx"));
    // Under the cap but past the room: named too.
    write_file(project / "AGENTS.md", std::string(2000, 'y'));
    CHECK(contains(drv::project_agents_block(p, 1000), "too large"));
    CHECK(contains(drv::project_agents_block(p, 100000), std::string(2000, 'y')));
    // Not UTF-8: named.
    write_file(project / "AGENTS.md", "\xff\xfe bad\n");
    CHECK(contains(drv::project_agents_block(p, 100000), p + "/AGENTS.md was not read: it is not UTF-8 text."));

    // The launcher's text: the committed definition, then the block; with none, no leading blank lines.
    write_file(project / "AGENTS.md", "R\n");
    CHECK(drv::launcher_startup_text("PREFIX\n\n", p) ==
          "PREFIX\n\n<<< nexus: the project's AGENTS.md >>>\nThe project's rules, from " + p +
              "/AGENTS.md:\n\nR\n\n<<< nexus: end of the project's AGENTS.md >>>\n");
    CHECK(drv::launcher_startup_text("", p).rfind("<<< nexus: the project's AGENTS.md >>>", 0) == 0);
    CHECK(drv::launcher_startup_text("ONLY", (root / "no-such").string()) == "ONLY");
}
#endif

// backends.py: where each harness takes the instructions.
void handed_over_as_v1() {
    const std::string ins = "STANDING";
    drv::JsonValue doc;

    std::string line = drv::with_session_open_instructions(
        drv::Harness::Codex, R"({"jsonrpc":"2.0","id":3,"method":"thread/start","params":{"cwd":"/w"}})", ins);
    CHECK(drv::parse_json(line, doc).is_ok() && doc.get("params")->get_str("developerInstructions") == ins);
    line = drv::with_session_open_instructions(
        drv::Harness::Codex, R"({"jsonrpc":"2.0","id":3,"method":"thread/resume","params":{"threadId":"t"}})", ins);
    CHECK(drv::parse_json(line, doc).is_ok() && doc.get("params")->get_str("developerInstructions") == ins);

    for (const char* method : {"session/new", "session/load"}) {
        line = drv::with_session_open_instructions(
            drv::Harness::Antigravity,
            std::string(R"({"jsonrpc":"2.0","id":2,"method":")") + method + R"(","params":{"cwd":"/w"}})", ins);
        CHECK(drv::parse_json(line, doc).is_ok());
        const auto* meta = doc.get("params") ? doc.get("params")->get("_meta") : nullptr;
        const auto* sp = meta && meta->get("antigravity") ? meta->get("antigravity")->get("systemPrompt") : nullptr;
        CHECK(sp != nullptr && sp->get_str("append") == ins);
    }
    // Grok's session open carries nothing; its first prompt carries the resource, first.
    const std::string grok_open = R"({"jsonrpc":"2.0","id":2,"method":"session/new","params":{"cwd":"/w"}})";
    CHECK(drv::with_session_open_instructions(drv::Harness::Grok, grok_open, ins) == grok_open);
    line = drv::with_first_prompt_instructions(
        drv::Harness::Grok,
        R"({"jsonrpc":"2.0","id":4,"method":"session/prompt","params":{"sessionId":"s","prompt":[{"type":"text","text":"hi"}]}})",
        ins);
    CHECK(drv::parse_json(line, doc).is_ok());
    const auto* parts = doc.get("params") ? doc.get("params")->get("prompt")->as_array() : nullptr;
    CHECK(parts != nullptr && parts->size() == 2);
    if (parts != nullptr && parts->size() == 2) {
        const auto& r = (*parts)[0];
        CHECK(r.get_str("type") == std::string("resource"));
        CHECK(r.get("resource")->get_str("uri") == std::string("nexus://ai/startup"));
        CHECK(r.get("resource")->get_str("mimeType") == std::string("text/plain"));
        CHECK(r.get("resource")->get_str("text") == ins);
        CHECK((*parts)[1].get_str("text") == std::string("hi"));
    }
    // Muse: a text part, the instructions and a blank line, first in the first prompt.
    line = drv::with_first_prompt_instructions(
        drv::Harness::Muse,
        R"({"jsonrpc":"2.0","id":4,"method":"turn/start","params":{"sessionId":"s","input":[{"type":"text","text":"hi"}]}})",
        ins);
    CHECK(drv::parse_json(line, doc).is_ok());
    parts = doc.get("params") ? doc.get("params")->get("input")->as_array() : nullptr;
    CHECK(parts != nullptr && parts->size() == 2 && (*parts)[0].get_str("text") == ins + "\n\n");
    // Nothing changes for an empty text, another harness or another method.
    const std::string codex_turn = R"({"jsonrpc":"2.0","id":4,"method":"turn/start","params":{"input":[]}})";
    CHECK(drv::with_first_prompt_instructions(drv::Harness::Codex, codex_turn, ins) == codex_turn);
    CHECK(drv::with_session_open_instructions(drv::Harness::Codex, codex_turn, ins) == codex_turn);
    CHECK(drv::with_session_open_instructions(drv::Harness::Codex, grok_open, "") == grok_open);
    CHECK(drv::instructions_ride_first_prompt(drv::Harness::Grok) && drv::instructions_ride_first_prompt(drv::Harness::Muse));
    CHECK(!drv::instructions_ride_first_prompt(drv::Harness::Claude) && !drv::instructions_ride_first_prompt(drv::Harness::Codex));
}

// The words every conversation gets, against v1.0.80's files (their sha256, as v1 strips them), and which harness is
// told of the project shell: v1's PROJECT_HARNESSES only, never Claude or Codex, which have shells of their own.
void words_as_v1() {
    // The table names a tool for a command only when the AI has it (policy/nova_steer.py: "Only a command whose tool exists").
    CHECK(drv::tool_table({}).empty() && drv::tool_table({"nexus_health"}).empty());
    CHECK(drv::tool_table({"nexus_bus_send", "nexus_sprint"}) ==
          "Inside nexus, use the nexus MCP tools, not the nova-* commands. Each command below has a nexus tool that does its "
          "work:\n- `nova-bus send` -> nexus_bus_send\n- `nova-sprint` -> nexus_sprint");
    const auto sha = [](std::string_view s) {
        return drv::sha256_hex(drv::ByteSpan(reinterpret_cast<const std::uint8_t*>(s.data()), s.size()));
    };
    CHECK(sha(drv::kAiSetupGuide) == "e1c180bcc39fe11d95f488880b1602118eba366c59303cf0eebca81f08c9ec48");
    CHECK(sha(drv::kFileAccessRule) == "55068598be7460737a8ee1840d018e7801e686156aa55412b0b307656663c49a");
    CHECK(drv::extra_dirs_line({}).empty());
    CHECK(drv::extra_dirs_line({"/a", "/b"}) == "\nBeyond your assigned project you may read /a, /b.");
    using H = drv::Harness;
    for (const H h : {H::Claude, H::Codex, H::Grok, H::Antigravity, H::Muse}) {
        const std::string lines = drv::compose_startup_context(h, "", "", "/work", true, false, true);
        const bool shell = h == H::Grok || h == H::Antigravity || h == H::Muse;
        CHECK(contains(lines, "project_shell tool there") == shell);
        CHECK(drv::memory_reachable(h, false, true) == (shell || h == H::Codex));
        CHECK(drv::child_choice_line(h).empty() == shell);
    }
    // v1's own lines, byte for byte but for the worker types by effort, told once they are known (driver.py:36-45, 99-101; grok_account.py child_line; ai_dirs.py
    // place_text), after one another in v1's order.
    const std::string project = "\nYour assigned project is /work. Use the nexus_project project_shell tool there for "
                                "files, Git, builds, tests and your project initialization.";
    const std::string place = "\n/work is your one working place, on every account and in every conversation: your "
                              "project shell starts there, and so does every sub-agent's, so give a sub-agent the full "
                              "paths it needs there.";
    const std::string choice(drv::kChildChoice);
    CHECK(sha(drv::kChildChoice) == "d9f6f8ed1e17b50a727b61b1258007c74a8e5bf0745b5abc31872b1c6a587d7c");
    CHECK(drv::compose_startup_context(H::Grok, "", "", "/work", true, false, true) ==
          project +
              "\nFind nexus_project tools with search_tool. Only use_tool with listed names. Board actions use "
              "nexus_project__nexus_bus_status. A refused call can cancel all children. Tell workers too. Direct children "
              "need subagent_type nexus-worker (depth 1). For parallel independent work call "
              "nexus_project__nexus_child_batch once with action submit, tasks and the requested limit. Batches refill "
              "automatically. Background children can outlive your reply.\n" +
              choice +
              " nexus-worker runs at medium; a nexus_child_batch task takes an effort." +
              place);
    // Its worker types, once its account has said its levels (v1 grok_account.py child_line).
    CHECK(contains(drv::compose_startup_context(H::Grok, "", "", "/work", true, false, true, {"xhigh", "high", "medium", "low"}),
                   choice + " nexus-worker runs at medium, nexus-worker-<effort> (xhigh, high, low) at that effort; a "
                            "nexus_child_batch task takes an effort."));
    // A tool its endpoint does not serve is not named (nothing in v2 runs the batches yet).
    const std::string no_batches = drv::compose_startup_context(H::Grok, "", "", "/work", true, false, false);
    CHECK(!contains(no_batches, "nexus_child_batch"));
    CHECK(contains(no_batches, "nexus-worker (depth 1). Background children can outlive your reply.\n"));
    CHECK(contains(no_batches, " nexus-worker runs at medium." + place));
    const std::string muse = drv::compose_startup_context(H::Muse, "", "", "/work", true, false, true);
    CHECK(muse.rfind(project + "\nMuse's own shell and file tools are off here by design: your shell is the nexus MCP "
                               "tool mcp__nexus__project_shell.\nYou can start sub-agents with subagent_spawn (default "
                               "general-purpose or spark: muse-spark-1.3, medium effort; wonder: muse-wonder-1.0, "
                               "medium): each has your nexus tools and no others. " +
                         choice + " They keep running after your reply ends",
                     0) == 0);
    // What Codex's line says of a child's effort is what Codex is set to.
    bool medium = false;
    for (const std::string& arg : drv::codex_config_overrides({}, "", "", true, 8))
        medium = medium || arg == "agents.default_subagent_reasoning_effort=\"medium\"";
    CHECK(medium);
}

// ai_identity.py resolve's refusals, in its words, each from a row that is right but for one thing.
void registry_rows_as_v1() {
    std::vector<std::string> cmd;
    CHECK(drv::parse_identities_config("{}", cmd).is_ok() && cmd == std::vector<std::string>{"nova-config"});
    CHECK(drv::parse_identities_config(R"({"nova_config":["/x","-d"]})", cmd).is_ok());
    CHECK((drv::registry_show_argv(cmd, "ivy") == std::vector<std::string>{"/x", "friend", "show", "ivy", "--json", "-d"}));
    for (const char* bad : {"[]", "nope", R"({"nova_config":[]})", R"({"nova_config":"x"})", R"({"nova_config":["x",""]})"})
        CHECK(!drv::parse_identities_config(bad, cmd).is_ok() && cmd.empty());

    const auto answer = [](const std::string& fields) {
        return R"({"result":{"status":"ok"},"items":[{"kind":"friend","fields":{)" + fields + "}}]}";
    };
    const std::string who = R"("name":"ivy","harness":"grok","enabled":true)";
    const std::string start = R"(,"startup":{"home":"/h","prefix":"P","files":["A.md"]})";
    drv::CommittedInstructionsRequest d;
    CHECK(drv::parse_registry_definition(answer(who + R"(,"model":"m1","note":null)" + start), "ivy", "grok", d).is_ok());
    CHECK(d.home_repo_dir == "/h" && d.prefix == "P" && d.files == std::vector<std::string>{"A.md"} && d.model == "m1");
    CHECK(d.definition_json == R"({"name": "ivy", "harness": "grok", "model": "m1", "note": null})");
    const auto refused = [&](const std::string& text, const std::string& harness, const std::string& words) {
        const auto st = drv::parse_registry_definition(text, "ivy", harness, d);
        CHECK(!st.is_ok() && st.message() == words);
        if (st.message() != words) std::fprintf(stderr, "got: %s\nwant: %s\n", st.message().c_str(), words.c_str());
    };
    refused("nope", "grok", "nova-config could not read the AI registry");
    refused(R"({"result":{"status":"error"},"items":[]})", "grok", "nova-config could not read the AI registry");
    refused(R"({"result":{"status":"ok"},"items":[]})", "grok", "nova-config returned no unique definition for ivy");
    refused(answer(R"("name":"ivy","harness":"grok","enabled":false)" + start), "grok", "ivy is missing or disabled in nova-config");
    refused(answer(R"("name":"ada","harness":"grok","enabled":true)" + start), "grok", "ivy is missing or disabled in nova-config");
    refused(answer(who + R"(,"model":"a b")" + start), "grok", "invalid harness or model in the nova-config definition for ivy");
    refused(answer(who + start), "muse", "ivy uses the grok harness in nova-config; the configured driver is muse");
    refused(answer(who), "grok", "no startup definition for ivy in nova-config");
    refused(answer(who + R"(,"startup":{"home":"h","prefix":"P","files":["A.md"]})"), "grok",
            "ivy needs an absolute home checkout and startup prefix");
    refused(answer(who + R"(,"startup":{"home":"/h","prefix":" ","files":["A.md"]})"), "grok",
            "ivy needs an absolute home checkout and startup prefix");
    refused(answer(who + R"(,"startup":{"home":"/h","prefix":"P","files":[]})"), "grok", "ivy needs an ordered list of home files");
    refused(answer(who + R"(,"startup":{"home":"/h","prefix":"P","files":[1]})"), "grok",
            "home files must be relative paths inside the checkout");
}

}  // namespace

int main() {
#if !defined(_WIN32)
    const fs::path root = fs::canonical(fs::current_path()) / "startup-text";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root);
    memory_text_as_v1(root);
    own_memory(root);
    agents_block_as_v1(root);
    fs::remove_all(root, ec);
#endif
    handed_over_as_v1();
    words_as_v1();
    registry_rows_as_v1();
    std::printf("app_drivers_startup_text_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails == 0 ? 0 : 1;
}
