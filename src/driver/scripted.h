// A driver from a script (src/driver/scripted.cpp, whose top lists the script's steps): the fake driver the server's
// tests start, and the Mock provider's driver, a verb of the one program (docs/setup.md, "Testing without an AI
// account"). POSIX, like nexus-server.

#pragma once

#include <string>

namespace nexus::driver {

// The fake driver: `nexus-fake-driver --cwd DIR --script FILE ...` (tests/driver).
int scriptedDriverMain(int argc, char** argv);
// The Mock provider's driver: `nexus server mock-driver --cwd DIR [--ai NAME] ...`, the built-in script alone.
int mockDriverMain(int argc, char** argv);
// The Mock's script: hello, then each prompt answered with the AI's name, the prompt and a canned markdown reply;
// `/mock out-of-credits` answered with a usage limit.
std::string mockScript();
// A stream step's text as the Mock says it: every {ai} replaced by `ai` and every {prompt} by `prompt`.
std::string mockFillIn(std::string text, const std::string& ai, const std::string& prompt);

} // namespace nexus::driver
