// How the window reaches nexus-server, as mosh reaches mosh-server: over ssh it runs `nexus-server new` on the server's
// machine (in the login shell there, so its PATH is the person's), which prints one line, `NEXUS CONNECT <port> <key>`,
// and exits; then the window talks UDP to that port with that key (link/mosh_link.h). The key is printed only on that
// line, read only from it, and never logged, written to a file or put in an error message.
//
// The line is bound to the window's own request by a nonce: the window makes 16 random bytes for each bootstrap and
// writes them, as 32 lowercase hex digits and a newline, on the command's standard input (never in its arguments or
// environment, which `ps` and the login shell's files can read), with kNonceVariable=stdin in its environment to say so;
// nexus-server new reads it there and ends its line with ` nonce <it>`. The window takes only the line that carries its
// own nonce, from a command that exited 0, as the last line of what it printed: whatever a login file prints comes
// before the server's line and cannot know the nonce, so it can neither stand in for the line nor spoil it unseen. A
// server from before the nonce prints a line without one, which is refused with what to do (update nexus-server).

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "command.h"
#include "sync/formats.h"

namespace nexus::link {

struct Connect {
    std::string port;
    std::string key;
    std::uint32_t format = 1;   // the state format the server sends on this link: 1 when the line states none
    // The server's Hello (sync/formats.h): from the line's `hello` when it states one, else that of a server from
    // before Hello, which speaks `format` and works with every older one.
    sync::Hello hello = sync::statedFormat(1);
    // The window's nonce, as the line echoes it (kNonceDigits lowercase hex digits); empty when the line has none.
    std::string nonce = {};
};

// The nonce's length in hex digits: 16 random bytes.
inline constexpr std::size_t kNonceDigits = 32;

// True for exactly kNonceDigits lowercase hex digits.
bool nonceUsable(std::string_view nonce);

// A fresh nonce for one bootstrap: kNonceDigits lowercase hex digits of 16 bytes from the system's random source (the
// one the session key is made from). Throws if the source cannot be read.
std::string makeNonce();

// The nonce nexus-server new read on its standard input (`input`, at most kNonceMaxInput bytes of it): one usable nonce,
// then a newline or the end. False, with why (never quoting the input), for anything else.
inline constexpr std::size_t kNonceMaxInput = 64;
bool nonceFromInput(std::string_view input, std::string* nonce, std::string* why);

// The line nexus-server new prints. `format` 0 states none: the line a window that stated no format reads (one from
// before formats, which takes nothing after the key). `hello`, the server's Hello as sync::helloText, goes after the
// format, only to a window that stated a Hello: a window from before Hello reads nothing after the format.
std::string connectLine(const std::string& port, const std::string& key, std::uint32_t format = 0,
                        const std::string& hello = std::string());
// The line with the window's nonce after it (` nonce <nonce>`), for a window that sent one; the line as it is for one
// that sent none (a window from before the nonce reads nothing after the Hello).
std::string withNonce(const std::string& line, const std::string& nonce);
// True for exactly a CONNECT line: "NEXUS CONNECT", a port of 1 to 65535, and a key of 22 base64 characters (mosh's
// printable 128-bit key), then, optionally, "format" and a number from 1, then, optionally, "hello" and a Hello
// (sync::readHello), then, optionally, "nonce" and a nonce (nonceUsable), separated by single spaces.
bool parseConnect(const std::string& line, Connect* out);

// The words of a client's server command (--server-command, the client config's `server-command`): what it runs on the
// server's machine in place of `nexus-server new`, as the mock's `/usr/bin/env HOME=<home> <nexus-server> new --dir <dir>`
// (docs/mock.md). Words are separated by spaces or tabs, with no quoting. False, with why, when it has no word.
bool serverCommandWords(const std::string& text, std::vector<std::string>* words, std::string* why);

// The line ssh runs on the server's machine: `exec "$SHELL" -l -c '<command>'`, each word of the command quoted.
std::string remoteLine(const std::vector<std::string>& command);
// The same line for a bootstrap on this machine (Bootstrap::local), which /bin/sh runs: with SHELL unset or empty (a
// window started by a desktop's or a service manager's environment that has none; the Linux cold run of 2026-12-04,
// "exec: : Permission denied"), the login shell is /bin/sh, never an empty program. Not used over ssh, where the line
// is read by the person's own login shell, which need not take `${SHELL:-...}` (fish does not), and sshd sets SHELL.
std::string localLine(const std::vector<std::string>& command);

struct Bootstrap {
    std::string ssh = "/usr/bin/ssh";
    std::string host;                                           // as ssh takes it
    std::vector<std::string> command = {"nexus-server", "new"}; // run there in the login shell
    int timeoutSeconds = 30;
    // The state format the window reads, stated to nexus-server new in its environment (sync/formats.h); 0 states
    // none, as a window before formats did. From format 4 (kHelloFormat) the window also states its Hello: this
    // build's (sync::kWindowHello) at this build's format, and at an older format (a test's window of that build) the
    // format as its proto, 1 as its min_peer and no schema build version, as such a window did; a format below 4 states
    // no Hello, as a window from before Hello did.
    std::uint32_t stateFormat = sync::kStateFormat;
    // The window's client id and the number of its first action in the session: `--client <id> --next <n>` after the
    // command (server/server.h), so that a session made again sends again, under their own numbers, the actions it has
    // no acknowledgement for, and the server skips those it applied. Empty: the window names itself not.
    std::string client;
    std::uint64_t next = 1;
    // Ask only a running server, and start none: kAskRunningVariable=1 in nexus-server new's environment, which a
    // server from before it ignores (it starts one when none runs, as before). The window's link sets it once it has
    // heard a server (sync/redial.h).
    bool askRunning = false;
    // The server's numeric address the window sends its UDP to (the address resolveHost found):
    // kUdpAddressVariable=<it> in nexus-server new's environment, so that the session's UDP port is bound on that
    // address alone, not on every interface. Empty: states none, and the server binds every interface, as before; a
    // server from before it ignores it.
    std::string udpAddress;
    // The window takes the server's client UI bundle (sync/ui_bundle.h): its Hello names sync::kCapUiBundle and says
    // this stamp of its own bundle (empty: it has no bundle file). Unset: it takes none and says nothing, as a window
    // from before it. The link sets it afresh before every bootstrap (ClientLink::Options::uiBundleStamp).
    std::optional<std::string> uiBundle;
    // Run the command on this machine, in the login shell, with no ssh (`/bin/sh -c` and the line ssh would run):
    // nexus-link-relay's --local, for the window on Windows whose server is the one in WSL2, beside the relay. The host
    // is then only a name for messages.
    bool local = false;
};

// The variable that tells nexus-server new to ask only a running server.
inline const char* const kAskRunningVariable = "NEXUS_ASK_RUNNING";

// The variable that tells nexus-server new its window's nonce is on standard input (its value is kNonceOnStdin): the
// variable says only where the nonce is, never the nonce itself.
inline const char* const kNonceVariable = "NEXUS_CONNECT_NONCE";
inline const char* const kNonceOnStdin = "stdin";

// The variable that names the address the session's UDP port is bound on.
inline const char* const kUdpAddressVariable = "NEXUS_UDP_ADDRESS";

// True for a numeric IPv4 or IPv6 address (no name, no scope), the only kind a session binds on.
bool udpAddressUsable(std::string_view address);

// The Hello the bootstrap states, if it states one.
bool statesHello(const Bootstrap& b, sync::Hello* out);

// True for a host ssh can take as its destination: one word, with no spaces or control characters, not starting
// with - (which ssh would read as one of its own options). False with why. Every ssh call the link makes also puts
// the host after "--", so nothing that follows it is read as an option. bootstrap and resolveHost refuse a host this
// refuses before they run anything, as the window's --server and its config's server do.
bool sshHostUsable(std::string_view host, std::string* why);

// The ssh command that runs it (with local, /bin/sh -c and the same line): no terminal, never a password prompt (BatchMode: the window has no terminal to ask in).
// The command runs under `env NEXUS_STATE_FORMAT=<n>` when the bootstrap states a format, `NEXUS_HELLO=<hello>` when
// it states a Hello, `NEXUS_ASK_RUNNING=1` with askRunning, and always `NEXUS_CONNECT_NONCE=stdin`; `--client <id>
// --next <n>` follows it when the bootstrap names a client. Its input is empty: bootstrap puts the nonce there.
Command bootstrapCommand(const Bootstrap& b);

// The safe diagnostic for a failed mobile bootstrap. Raw command output can include a session key.
std::string bootstrapDiagnostic(const CommandResult& r);

// Runs the command over ssh with `run`, a fresh nonce on its standard input, and reads its output for the CONNECT line.
// True only when the command exited 0 and the last line it printed (ended by a newline, with nothing after it) is the
// one CONNECT line in its output and carries the nonce. False, with why (what ssh or the command printed on standard
// error among it, never the key or the nonce), otherwise.
// A mobile window requests the short line. Wire-version refusals must still reach the retry decision.
bool bootstrap(const Bootstrap& b, const CommandRunner& run, Connect* out, std::string* why, bool brief = false);

// The numeric address of the host ssh reaches: ssh's own HostName for it (`ssh -G host`, run with `run`), resolved,
// IPv4 first.
bool resolveHost(const Bootstrap& b, const CommandRunner& run, std::string* ip, std::string* why);

} // namespace nexus::link
