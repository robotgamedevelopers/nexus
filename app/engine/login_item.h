// nexus opened again after a crash, by launchd (macOS). tools/nexus-switch makes nexus's login item one that is started again
// whenever it ended by a fault: a signal, or a status that is not 0. So 0 is said of every end that somebody chose (quit from
// the menu or in the window, SIGTERM, a log-out, a shutdown), and nothing else brings nexus back from it.
//
// launchd sees the end only of what it started. Opened by a person, nexus has launchd start it, and ends (macos_client_main.mm).
#pragma once

#include <cstring>

namespace nexus::app::engine {

// v1's name for it (macos/com.robotgamedevelopers.nexus-client.plist), which tools/nexus-switch knows as ITEM.
inline constexpr char kLoginItem[] = "com.robotgamedevelopers.nexus-client";

// `service`: XPC_SERVICE_NAME, which launchd gives what it starts. An app that is opened has "application.<identifier>...".
inline bool opened_by_login_item(const char* service) {
    return service != nullptr && std::strcmp(service, kLoginItem) == 0;
}

// Whether a start is one to hand to launchd: a person's, with no word beside the program's name. launchd starts the login item
// with none, so one that has options stays what it is, and nothing opens it again.
inline bool hands_to_login_item(int argc, bool by_login_item) { return argc <= 1 && !by_login_item; }

// The status of a start that was refused, for a cause the person is told of and mends. launchd would try it again every ten
// seconds, with the same notice each time.
inline int refused_exit(int status, bool by_login_item) { return by_login_item ? 0 : status; }

// Has launchd start it now, unless it runs. False: launchd does not have it (it is turned off, or was not loaded since the
// login), or did not answer in ten seconds.
bool login_item_opened();

}  // namespace nexus::app::engine
