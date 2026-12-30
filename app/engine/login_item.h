// nexus opened again after a crash, by launchd (macOS). tools/nexus-switch makes nexus's login item one that is started again
// whenever it ended by a fault: a signal, or a status that is not 0. So 0 is said of every end that somebody chose (quit from
// the menu or in the window, SIGTERM, a log-out, a shutdown), and nothing else brings nexus back from it.
//
// launchd sees the end only of what it started. Opened by a person, nexus has launchd start it, and ends (macos_client_main.mm).
#pragma once

#include <csignal>
#include <cstring>
#include <functional>
#include <string>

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

// The login item in the file `plist` runs `program`, and again after a crash. v1's, or one for another copy, is not that.
#if defined(__APPLE__)
bool login_item_runs(const std::string& plist, const std::string& program);
#endif

// Has launchd start it now, unless it runs. refused: launchd does not have it (it is turned off, or was not loaded since the
// login). silent: no answer in that time, and it may start it yet.
enum class Asked { opened, refused, silent };
Asked ask_launchd(const std::string& launchctl, int ask_ms);

// What a person's start comes to. A silent launchd is asked once more, just before this one would stay: one that was only slow
// has the item running by then, and this gives way. `say`, where it stays: what the person is told.
struct HandOver {
    bool leaves = false;
    std::string say;
};
HandOver hand_over(const std::function<Asked()>& ask);

// For the login item that finds another nexus: it holds still until that one, which listens at `socket` and has the lock beside it,
// has ended, and says how. A nexus that ends in order removes its socket and takes its number out of the lock, in that order
// (core/platform/posix.cpp Listener::close), and one that crashed does neither. So launchd's comes up after the crash of one it did
// not start. Where the two do not agree, or cannot be looked at, it is not known: a nexus that was quit has to stay so, and
// launchd's does not come up.
//
// It has nothing to end in order: SIGTERM ends the process with 0 while it holds still, for launchd opens it again after an end by
// a signal. `asked`: what the caller's own handler of SIGTERM sets; one that came before is not waited past (unknown). That
// handler is there again when this returns.
enum class Ended { in_order, crashed, unknown };
Ended holder_ended(const std::string& socket, const volatile std::sig_atomic_t& asked);

}  // namespace nexus::app::engine
