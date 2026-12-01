// The AI launcher (docs/launcher.md): `nexus server launch <command> ...`, the short-lived process the server runs in
// front of every AI's driver. It reads the server's profile and the AI's registry row and committed home, decides the
// driver's flags (policy.star, run by the embedded Starlark engine), writes the AI's information and the nova-*
// stand-ins, and execs the driver with its standing instructions on a descriptor. The commands, their arguments and
// every word they say are policy/nexus_policy.py's, which stays in the tree as the reference: the shared corpus
// (tests/launcher) runs both and fails on any difference.
//
//   launch primary-driver <harness> <program> [<argument>...]
//   launch ai-driver <profile> <ai> <harness> <program> [<argument>...]       (friend-driver: its old name)
//   launch driver <profile> <ai> <node> <entry> [<argument>...]               (the Claude driver of before)
//   launch check <profile> <ai> [--account NAME] [--resuming]
//   launch identity <profile> <ai> [--harness H]
//   launch bus-roster <profile> [--startup-policy]
//   launch bus-grants <profile>
#pragma once

namespace nexus::server {

// argv[0] is this program, argv[1] "launch". Returns the exit status, or does not return (the driver runs).
int launchMain(int argc, char** argv);

}  // namespace nexus::server
