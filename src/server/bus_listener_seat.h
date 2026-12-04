// One bus listener per AI (AGENTS.md "Sessions"; models/BusListenerSeat.tla). An AI whose Claude driver holds its
// message bus listener (the registry's startup.bus_listener with no bus_owner: nexus_policy gives the driver
// `--bus-listener`) may have several sessions open, each with its own driver. Only one of them holds the listener:
// the continuing session, the AI's first open session on its default instance (Hub::noteSession, the session
// Hub::deliverBus delivers to). A driver holds it when it was started holding it; a start holds it only for the
// continuing session and only while no other driver of the AI holds it. When the continuing session changes (it was
// closed), an idle driver holding the listener elsewhere, and the continuing session's own driver started without it,
// are ended quietly, so that the next start of the continuing session's driver holds it.
//
// Drivers (src/server/drivers.cpp spawnArgv, followListener) asks these; tests/model/bus_listener_seat_walk.cpp
// checks that their behaviours are behaviours of the model. Pure: no OS, no clock.

#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "sync/sessions.h"

namespace nexus::server {

// A running driver of one AI, as the seat sees it.
struct SeatDriver {
    sync::SessionId id = 0;
    bool holds = false;     // it was started holding the AI's listener
    bool idle = false;      // no turn open or starting, no work held: it may be ended quietly
};

// Whether a driver starting now for session `id`, of an AI whose continuing session is `continuing`, holds the AI's
// listener: `id` is the continuing session and no other running driver of the AI holds it.
bool takesListener(sync::SessionId id, sync::SessionId continuing, const std::vector<SeatDriver>& running);

// The idle drivers to end quietly so that the listener follows the continuing session: one holding it in a session
// that is not the continuing one, and the continuing session's own, started without it while none holds it. None when
// the AI's drivers take no listener (`listens` false: no driver of it said it holds one).
std::vector<sync::SessionId> listenerRetires(sync::SessionId continuing, const std::vector<SeatDriver>& running,
                                             bool listens);

// Where a launch through the server's driver policy (`<python> -I -m nexus_policy ai-driver <profile> ...`, possibly
// behind absolute wrapper programs that each exec the rest) has its python: the last absolute word before "-I", every
// word before it absolute. Npos when `argv` is no such launch.
std::size_t policyLauncherAt(const std::vector<std::string>& argv);

// A driver's start command, as given to a session that holds the listener (`holds`) or not. Holding: as it is. Not
// holding: without any `--bus-listener <grant>` pair, and, for a launch through the driver policy (which adds
// `--bus-listener` from the AI's registry row), with `--no-bus-listener` after it, which the policy takes away again.
std::vector<std::string> listenerArgv(std::vector<std::string> argv, bool holds);

} // namespace nexus::server
