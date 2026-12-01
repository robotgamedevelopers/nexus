// A test's own program: the engine's command line (nexus::policy::cliMain, src/policy/cli.h) where the build makes no
// nexus-policy link to the one program (Windows, and a configure without the program), for the tests that apply and
// preview rules. Never shipped, and never named nexus-policy (cmake/one_policy_program.cmake).

#include "policy/cli.h"

int main(int argc, char** argv) { return nexus::policy::cliMain(argc, argv); }
