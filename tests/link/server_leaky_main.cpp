// nexus-server-leaky's main (a test's alone, never shipped: CMakeLists.txt): the server mode of the one program, built
// against the leaky server, under its own name, so it is the server whatever it is named.

#include "program_modes.h"

int main(int argc, char** argv) {
    return nexusServerMain(argc, argv);
}
