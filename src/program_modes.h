// The modes of the one program, nexus (launch_mode.h says which a start is; src/nexus_main.cpp is its main()). Each
// takes argv as its own program would: argv[0] the program, then its own arguments.

#pragma once

// The window (src/main.cpp).
int nexusClientMain(int argc, char** argv);
// The server (src/server/main.cpp): `<verb> ...`, the verbs nexus-server always had.
int nexusServerMain(int argc, char** argv);
// The window's customization layer (src/ui_tool.cpp): `nexus ui show|set|unset|undo|history|help`.
int nexusUiMain(int argc, char** argv);
// In-app sign-in's stand-in for a browser (src/server/signin_open.cpp).
int nexusSigninOpenMain(int argc, char** argv);
// The window's link inside WSL2, for the native window on Windows (src/link/relay_main.cpp).
int nexusLinkRelayMain(int argc, char** argv);
// The Go helpers (tools/nexusgo export.go, in the c-archive libnexusgo.a): the whole argv, the helper's name as
// argv[0] or its verb as argv[1] (launch_mode.h kGoVerbs). Defined in Go, so declared here with C linkage.
extern "C" int nexus_go_main(int argc, char** argv);
