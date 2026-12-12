// Unit tests of the window's bootstrap (src/link/bootstrap.h): the CONNECT line, the request nexus-server new makes of
// the running server (src/server/server.h), the line ssh runs, and the bootstrap
// and host lookup over a fake command runner. No processes, no sockets, no network (the one address resolved is
// numeric, which getaddrinfo answers without asking anyone).

#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "link/bootstrap.h"
#include "server/server.h"
#include "sync/formats.h"

namespace {

using namespace nexus;
using namespace nexus::link;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

// A made-up key of the right shape: 22 base64 characters.
const char kKey[] = "AbCdEfGhIjKlMnOpQrSt+/";

// What every bootstrap states in nexus-server new's environment: its nonce is on standard input (never the nonce).
const std::string kNonceStdin = std::string(kNonceVariable) + "=" + kNonceOnStdin;

void connect_line_roundtrip() {
    Connect c;
    CHECK(parseConnect(connectLine("60001", kKey), &c));
    CHECK(c.port == "60001" && c.key == kKey && c.format == 1);    // a line that states no format: format 1
    CHECK(connectLine("60001", kKey) == "NEXUS CONNECT 60001 " + std::string(kKey));   // as before formats
    CHECK(parseConnect(connectLine("60001", kKey, 2), &c));
    CHECK(c.port == "60001" && c.key == kKey && c.format == 2);
    CHECK(connectLine("60001", kKey, 2) == "NEXUS CONNECT 60001 " + std::string(kKey) + " format 2");
    CHECK(c.hello == sync::statedFormat(2));    // a server from before Hello: its format, and every older one
    // A server of Hello: its Hello after the format, for a window that stated one.
    const std::string hello = sync::helloText(sync::Hello{6, 2});
    CHECK(parseConnect(connectLine("60001", kKey, 4, hello), &c));
    CHECK(c.port == "60001" && c.key == kKey && c.format == 4 && c.hello == (sync::Hello{6, 2}));
    CHECK(connectLine("60001", kKey, 4, hello) == "NEXUS CONNECT 60001 " + std::string(kKey) + " format 4 hello " +
        hello);
}

// What a window that states a format asks of nexus-server new, and what the server makes of each request: a window
// before formats states none, and is answered as before.
void new_request_states_the_format() {
    server::Client c;
    CHECK(server::newRequest(c) == "new");
    c.id = "window-1";
    c.next = 12;
    CHECK(server::newRequest(c) == "new window-1 12");
    c.format = 2;
    CHECK(server::newRequest(c) == "new window-1 12 format 2");
    server::Client read;
    CHECK(server::parseNewRequest("new window-1 12 format 2", &read));
    CHECK(read.id == "window-1" && read.next == 12 && read.format == 2);
    CHECK(server::parseNewRequest("new format 3", &read));
    CHECK(read.id.empty() && read.next == 1 && read.format == 3);
    CHECK(server::parseNewRequest("new", &read) && read.format == 0);
    for (const char* bad : {"new format", "new format 0", "new format x", "new window-1", "new window-1 0",
            "new window-1 12 format", "new window-1 12 13", "news", "new  format 2", ""}) {
        CHECK(!server::parseNewRequest(bad, &read));
    }
    // A window below the server's floor (kMinPeer, 6) is refused in one ERROR line that says to update nexus: one
    // stating none (from before formats, read as format 1), and each format from 1 to 5.
    server::Client none;
    const std::string noneRefused = server::formatRefusalReply(none);
    CHECK(noneRefused.find("ERROR This window is too old for nexus-server") == 0);
    CHECK(noneRefused.find("update nexus.") != std::string::npos && noneRefused.find('\n') == std::string::npos);
    for (std::uint32_t f = 1; f < sync::kMinPeer; ++f) {
        none.format = f;
        CHECK(server::formatRefusalReply(none).find("ERROR This window is too old for nexus-server") == 0);
    }
    none.format = 1;
    CHECK(server::helloOf(none) == sync::statedFormat(1));
    // A window of Hello states it after the format; the server reads it back, and decides on it.
    server::Client hello;
    hello.id = "window-1";
    hello.next = 12;
    hello.format = 6;
    hello.hasHello = true;
    hello.hello = sync::Hello{6, 1};
    const std::string asked = server::newRequest(hello);
    CHECK(asked == "new window-1 12 format 6 hello " + sync::helloText(sync::Hello{6, 1}));
    CHECK(server::parseNewRequest(asked, &read));
    CHECK(read.id == "window-1" && read.next == 12 && read.format == 6 && read.hasHello);
    CHECK(read.hello == (sync::Hello{6, 1}) && server::helloOf(read) == read.hello);
    CHECK(server::formatRefusalReply(read).empty());
    // A window of 5 that states its Hello is refused alike.
    server::Client five = hello;
    five.format = 5;
    five.hello = sync::Hello{5, 1};
    CHECK(server::formatRefusalReply(five).find(
        "ERROR This window is too old for nexus-server (it reads state format 5") == 0);
    for (const std::string& bad : {std::string("new hello"), std::string("new format 4 hello"),
                                   std::string("new format 4 hello zz"), std::string("new format 4 hello 00"),
                                   "new format 4 hello " + sync::helloText(sync::Hello{0, 1}),
                                   "new hello " + sync::helloText(sync::Hello{4, 1}) + " format 4"}) {
        CHECK(!server::parseNewRequest(bad, &read));
    }
    // min_peer: a server that works only with windows from proto 7 refuses this one in one ERROR line, which says
    // what to do; a window whose own min_peer this server is below is refused too, so it hears why at once.
    const std::string refused = server::formatRefusalReply(hello, sync::Hello{7, 7});
    CHECK(refused.find("ERROR This window is too old") == 0 && refused.find("update nexus.") != std::string::npos);
    CHECK(refused.find('\n') == std::string::npos);
    server::Client picky = hello;
    picky.hello = sync::Hello{6, 5};
    const std::string tooOld = server::formatRefusalReply(picky, sync::Hello{4, 1});
    CHECK(tooOld.find("ERROR nexus-server is too old") == 0 && tooOld.find("nexus-server stop") != std::string::npos);
    // Every other pairing works.
    CHECK(server::formatRefusalReply(picky, sync::Hello{5, 1}).empty());
    CHECK(server::formatRefusalReply(hello, sync::Hello{9, 4}).empty());
}

// The address the window sends its UDP to goes last in the request, and the server binds the session on it alone; only
// a numeric address is taken.
void new_request_names_the_udp_address() {
    server::Client c;
    c.id = "window-1";
    c.next = 12;
    c.format = 4;
    c.hasHello = true;
    c.hello = sync::Hello{4, 1};
    for (const char* address : {"127.0.0.1", "100.76.29.55", "fd7a:115c:a1e0::1", "::1"}) {
        c.udp = address;
        const std::string asked = server::newRequest(c);
        CHECK(asked == "new window-1 12 format 4 hello " + sync::helloText(sync::Hello{4, 1}) + " udp " + address);
        server::Client read;
        CHECK(server::parseNewRequest(asked, &read));
        CHECK(read.udp == address && read.format == 4 && read.hasHello && read.id == "window-1");
    }
    server::Client read;
    CHECK(server::parseNewRequest("new udp 127.0.0.1", &read) && read.udp == "127.0.0.1" && read.format == 0);
    CHECK(server::parseNewRequest("new", &read) && read.udp.empty());
    for (const char* bad : {"new udp", "new udp studio", "new udp 127.0.0.1.5", "new udp fe80::1%en0",
            "new udp 127.0.0.1 format 4", "new udp  127.0.0.1"}) {
        CHECK(!server::parseNewRequest(bad, &read));
    }
    CHECK(udpAddressUsable("10.0.0.1") && udpAddressUsable("::") && !udpAddressUsable("") &&
          !udpAddressUsable("localhost") && !udpAddressUsable("-1"));
    // The bootstrap states it in nexus-server new's environment, after the rest.
    Bootstrap b;
    b.host = "studio";
    b.stateFormat = 0;
    b.askRunning = true;
    b.udpAddress = "100.76.29.55";
    CHECK(bootstrapCommand(b).arguments.back() == remoteLine({"env", "NEXUS_ASK_RUNNING=1",
        "NEXUS_UDP_ADDRESS=100.76.29.55", kNonceStdin, "nexus-server", "new"}));
}

void connect_line_refusals() {
    const std::vector<std::string> bad = {
        "", "NEXUS CONNECT", "NEXUS CONNECT 60001", "MOSH CONNECT 60001 " + std::string(kKey),
        "NEXUS CONNECT 0 " + std::string(kKey), "NEXUS CONNECT 070 " + std::string(kKey),
        "NEXUS CONNECT 65536 " + std::string(kKey), "NEXUS CONNECT 6000a " + std::string(kKey),
        "NEXUS CONNECT 60001 " + std::string(kKey) + "A", "NEXUS CONNECT 60001 " + std::string(kKey).substr(1),
        "NEXUS CONNECT 60001  " + std::string(kKey), "NEXUS CONNECT 60001 AbCdEfGhIjKlMnOpQrSt-_",
        " NEXUS CONNECT 60001 " + std::string(kKey),
        "NEXUS CONNECT 60001 " + std::string(kKey) + " format 4 hello",
        "NEXUS CONNECT 60001 " + std::string(kKey) + " format 4 hello zz",
        "NEXUS CONNECT 60001 " + std::string(kKey) + " format 4 hallo " + sync::helloText(sync::kHello),
        "NEXUS CONNECT 60001 " + std::string(kKey) + " hello " + sync::helloText(sync::kHello),
    };
    for (const std::string& line : bad) {
        Connect c{"keep", "keep"};
        CHECK(!parseConnect(line, &c));
        CHECK(c.port == "keep");
    }
    CHECK(parseConnect("NEXUS CONNECT 65535 " + std::string(kKey), nullptr));
}

void remote_line_quotes_each_word() {
    CHECK(remoteLine({"nexus-server", "new"}) == "exec \"$SHELL\" -l -c ''\\''nexus-server'\\'' '\\''new'\\'''");
    // a quote inside a word: closed, escaped and reopened at each of the two levels
    CHECK(remoteLine({"it's"}) == "exec \"$SHELL\" -l -c ''\\''it'\\''\\'\\'''\\''s'\\'''");
}

void bootstrap_command_shape() {
    Bootstrap b;
    b.host = "studio";
    const Command c = bootstrapCommand(b);
    CHECK(c.program == "/usr/bin/ssh");
    // The window states the state format it reads and its Hello in nexus-server new's environment, which a server
    // before formats ignores, and one before Hello reads the format alone.
    const std::vector<std::string> want = {"-T", "-o", "BatchMode=yes", "-o", "ConnectTimeout=10", "--", "studio",
        remoteLine({"env", "NEXUS_STATE_FORMAT=" + std::to_string(sync::kStateFormat),
                    "NEXUS_HELLO=" + sync::helloText(sync::kWindowHello), kNonceStdin, "nexus-server", "new"})};
    CHECK(c.arguments == want);
    sync::Hello stated;
    CHECK(statesHello(b, &stated) && stated == sync::kWindowHello);
    b.stateFormat = 3;      // a window of format 3, from before Hello: the format alone
    CHECK(!statesHello(b, &stated));
    CHECK(bootstrapCommand(b).arguments.back() == remoteLine({"env", "NEXUS_STATE_FORMAT=3", kNonceStdin, "nexus-server",
        "new"}));
    b.stateFormat = 0;      // states none, as a window before formats
    CHECK(bootstrapCommand(b).arguments.back() == remoteLine({"env", kNonceStdin, "nexus-server", "new"}));
    // The nonce itself is never on the line, nor in what is shown: bootstrap writes it on standard input.
    CHECK(bootstrapCommand(b).input.empty());
}

// The relay's local bootstrap (nexus-link-relay --local, on Windows): the same line in /bin/sh on this machine, no ssh.
void bootstrap_command_local() {
    Bootstrap b;
    b.host = "localhost";
    b.local = true;
    b.client = "window-0123456789abcdef";
    const Command c = bootstrapCommand(b);
    CHECK(c.program == "/bin/sh");
    const std::vector<std::string> want = {"-c",
        localLine({"env", "NEXUS_STATE_FORMAT=" + std::to_string(sync::kStateFormat),
                    "NEXUS_HELLO=" + sync::helloText(sync::kWindowHello), kNonceStdin, "nexus-server", "new", "--client",
                    "window-0123456789abcdef", "--next", "1"})};
    CHECK(c.arguments == want);
    CHECK(c.shown.find("ssh") == std::string::npos);
    // With SHELL unset or empty, /bin/sh is the login shell (never `exec ""`); over ssh the line stays "$SHELL"'s.
    CHECK(localLine({"nexus-server", "new"}).starts_with("exec \"${SHELL:-/bin/sh}\" -l -c "));
    CHECK(c.arguments.back().starts_with("exec \"${SHELL:-/bin/sh}\" -l -c "));
    b.local = false;
    CHECK(bootstrapCommand(b).arguments.back().starts_with("exec \"$SHELL\" -l -c "));
}

// A link making its session again names its client and its first action, and asks only a running server: the variable
// after the format's and Hello's, and the client after the command.
// A client's server command (the mock's): its words in place of nexus-server new, the client's own after them.
void server_command_words() {
    std::vector<std::string> words;
    std::string why;
    CHECK(serverCommandWords("/usr/bin/env HOME=/m/home  /b/nexus-server\tnew --dir /m/server ", &words, &why));
    CHECK((words == std::vector<std::string>{"/usr/bin/env", "HOME=/m/home", "/b/nexus-server", "new", "--dir", "/m/server"}));
    CHECK(!serverCommandWords(" \t ", &words, &why) && words.empty() && why.find("empty") != std::string::npos);
    Bootstrap b;
    b.host = "h";
    b.stateFormat = 0;
    CHECK(serverCommandWords("/usr/bin/env HOME=/m/home /b/nexus-server new --dir /m/server", &b.command, &why));
    b.client = "c1";
    CHECK(bootstrapCommand(b).arguments.back() == remoteLine({"env", kNonceStdin, "/usr/bin/env", "HOME=/m/home", "/b/nexus-server", "new",
        "--dir", "/m/server", "--client", "c1", "--next", "1"}));
}

// A link making its session again names its client and its first action, and asks only a running server: the variable
// after the format's and Hello's, and the client after the command.
void bootstrap_command_reconnect() {
    Bootstrap b;
    b.host = "studio";
    b.client = "window-0123456789abcdef";
    b.next = 7;
    b.askRunning = true;
    const std::string format = "NEXUS_STATE_FORMAT=" + std::to_string(sync::kStateFormat);
    const std::string hello = "NEXUS_HELLO=" + sync::helloText(sync::kWindowHello);
    CHECK(bootstrapCommand(b).arguments.back() == remoteLine({"env", format, hello, "NEXUS_ASK_RUNNING=1",
        kNonceStdin, "nexus-server", "new", "--client", "window-0123456789abcdef", "--next", "7"}));
    b.stateFormat = 3;
    CHECK(bootstrapCommand(b).arguments.back() == remoteLine({"env", "NEXUS_STATE_FORMAT=3", "NEXUS_ASK_RUNNING=1",
        kNonceStdin, "nexus-server", "new", "--client", "window-0123456789abcdef", "--next", "7"}));
    b.stateFormat = 0;
    CHECK(bootstrapCommand(b).arguments.back() == remoteLine({"env", "NEXUS_ASK_RUNNING=1", kNonceStdin, "nexus-server", "new",
        "--client", "window-0123456789abcdef", "--next", "7"}));
    b.askRunning = false;
    CHECK(bootstrapCommand(b).arguments.back() == remoteLine({"env", kNonceStdin, "nexus-server", "new",
        "--client", "window-0123456789abcdef", "--next", "7"}));
}

CommandResult result(CommandResult::End end, int code, std::string out, std::string err) {
    CommandResult r;
    r.end = end;
    r.code = code;
    r.out = std::move(out);
    r.err = std::move(err);
    return r;
}

// The window's nonce as the fake server read it: the command's whole input, one nonce and a newline.
std::string nonceOf(const Command& c) {
    if (c.input.size() != kNonceDigits + 1 || c.input.back() != '\n') return std::string();
    return c.input.substr(0, kNonceDigits);
}

// A stand-in for nexus-server new: what a login file printed (`before`), then the server's line with the nonce it
// read on its input, as the real one prints it.
CommandRunner serverAnswers(const std::string& before, const std::string& line, int code = 0) {
    return [before, line, code](const Command& c, int) {
        return result(CommandResult::End::Exited, code, before + withNonce(line, nonceOf(c)) + "\n", "");
    };
}

void bootstrap_reads_connect_line() {
    Bootstrap b;
    b.host = "studio";
    int calls = 0;
    std::string sent;
    auto run = [&](const Command& command, int timeout) {
        ++calls;
        CHECK(timeout == 30);
        sent = nonceOf(command);
        // The nonce is on standard input alone: never in the arguments, which ps shows, nor in what a message shows.
        CHECK(nonceUsable(sent));
        for (const std::string& a : command.arguments)
            CHECK(a.find(sent) == std::string::npos);
        CHECK(command.shown.find(sent) == std::string::npos);
        return result(CommandResult::End::Exited, 0,
            "motd\r\nNEXUS CONNECT 60007 " + std::string(kKey) + " nonce " + sent + "\r\n", "");
    };
    Connect c;
    std::string why;
    CHECK(bootstrap(b, run, &c, &why));
    CHECK(c.port == "60007" && c.key == kKey && calls == 1 && c.nonce == sent);
    // Each bootstrap makes its own.
    const std::string first = sent;
    CHECK(bootstrap(b, run, &c, &why));
    CHECK(sent != first && nonceUsable(sent));
    // With a format and a Hello, as this build's server answers.
    const std::string line = connectLine("60001", kKey, 4, sync::helloText(sync::kHello));
    CHECK(bootstrap(b, serverAnswers("", line), &c, &why));
    CHECK(c.port == "60001" && c.format == 4 && c.hello == sync::kHello);
}

void mobile_bootstrap_reports_the_step() {
    Bootstrap b;
    b.host = std::string(180, 'x') + ".example";
    const std::string noise = "post-quantum\r\nmlkem768x25519-sha256\t" + std::string(300, 'x');
    const auto failure = [&](const CommandResult& r) {
        Connect connect;
        std::string why;
        CHECK(!bootstrap(b, [&](const Command&, int) { return r; }, &connect, &why, true));
        CHECK(why.size() <= 48 && why.find_first_of("\t\r\n") == std::string::npos);
        return why;
    };
    using End = CommandResult::End;
    auto r = result(End::Exited, 255, "", noise);
    CHECK(failure(r) == "The server did not start.");
    r.failureLine = "The server handshake failed.";
    CHECK(failure(r) == r.failureLine);
    r.failureCode = -42;
    r.err = "private command " + std::string(kKey);
    r.out = "NEXUS CONNECT 123 " + std::string(kKey) + "X";
    CHECK(bootstrapDiagnostic(r) ==
          "bootstrap exited with status 255: The server handshake failed. (handshake error -42)");
    r.failureLine.clear();
    r.failureCode.reset();
    CHECK(bootstrapDiagnostic(r) == "bootstrap exited with status 255: invalid CONNECT line");
    CHECK(failure(result(End::Exited, 127, "", noise)) == "The server command was not found.");
    CHECK(failure(result(End::TimedOut, 0, "", noise)) == "The server took too long to answer.");
    CHECK(failure(result(End::Exited, 0, "NEXUS CONNECT 123 " + std::string(kKey) + "X", noise)) ==
          "The server sent an invalid reply.");

    // Preserve the exact update instruction for ClientLink's wire-version decision.
    const std::string upgrade = sync::windowRefusal(2, 4);
    Connect c;
    std::string why;
    CHECK(!bootstrap(b, [&](const Command&, int) { return result(End::Exited, 1, "", upgrade); }, &c, &why, true));
    CHECK(sync::refusalIn(why) == upgrade);
}

// The refusals of a CONNECT line not bound to its request give a phone the short caption, like every other step: never
// the command, the host, either key or the nonce (audit r2, identity, rebased onto the mobile captions).
void mobile_bootstrap_refuses_unbound_line_briefly() {
    Bootstrap b;
    b.host = std::string(180, 'x') + ".example";
    const std::string forged = "NEXUS CONNECT 60500 AAAAAAAAAAAAAAAAAAAAAA";
    const std::string real = "NEXUS CONNECT 60001 " + std::string(kKey);
    auto caption = [&](const CommandRunner& run) {
        Connect c;
        std::string why;
        CHECK(!bootstrap(b, run, &c, &why, true));
        CHECK(c.port.empty() && c.key.empty());
        CHECK(why.size() <= 48 && why.find_first_of("\t\r\n") == std::string::npos);
        CHECK(why.find(kKey) == std::string::npos && why.find("AAAAAAAAAAAAAAAAAAAAAA") == std::string::npos &&
              why.find("example") == std::string::npos);
        return why;
    };
    using End = CommandResult::End;
    CHECK(caption(serverAnswers(forged + "\n", real)) == "The server sent an invalid reply.");
    CHECK(caption(serverAnswers(forged + "\nx", real)) == "The server sent an invalid reply.");
    CHECK(caption([&](const Command&, int) { return result(End::Exited, 0, real + "\n", ""); }) ==
          "Update nexus-server on the server.");
    CHECK(caption([&](const Command&, int) {
              return result(End::Exited, 0, withNonce(real, std::string(kNonceDigits, '0')) + "\n", "");
          }) == "The server sent an invalid reply.");
    // The one bound line is still taken on a phone.
    Connect c;
    std::string why;
    CHECK(bootstrap(b, serverAnswers("motd\n", real), &c, &why, true));
    CHECK(c.port == "60001" && c.key == kKey);
}

// The line is taken only when it is bound to this request (audit r2, identity): the remote runs nexus-server new
// through the login shell, so what a login file prints comes before the server's own line. Each case is refused, the
// key of neither line is quoted, and nothing is handed back.
void bootstrap_takes_only_its_own_line() {
    Bootstrap b;
    b.host = "studio";
    const std::string forgedKey = "AAAAAAAAAAAAAAAAAAAAAA";
    const std::string forged = "NEXUS CONNECT 60500 " + forgedKey;
    const std::string real = "NEXUS CONNECT 60001 " + std::string(kKey);
    auto refused = [&](const CommandRunner& run, const char* says) {
        Connect c;
        c.port = "1";
        std::string why;
        const bool taken = bootstrap(b, run, &c, &why);
        CHECK(!taken);
        CHECK(c.port.empty() && c.key.empty());
        if (why.find(says) == std::string::npos) {
            std::fprintf(stderr, "wanted \"%s\" in: %s\n", says, why.c_str());
            ++failures;
        }
        CHECK(why.find(kKey) == std::string::npos && why.find(forgedKey) == std::string::npos);
        CHECK(why.find(std::string(kNonceDigits, 'a')) == std::string::npos &&
              why.find(std::string(kNonceDigits, '0')) == std::string::npos);
    };
    // A forged line before the real one, with no nonce or with one of its own: two lines.
    refused(serverAnswers(forged + "\n", real), "more than one CONNECT line");
    refused(serverAnswers(forged + " nonce " + std::string(kNonceDigits, 'a') + "\n", real), "more than one CONNECT line");
    refused(serverAnswers("motd\r\n", real + "\r\n" + forged), "more than one CONNECT line");
    // Glue: a forged line, then text with no newline, which the server's line is glued onto, so that it no longer
    // parses and the forged one is the only one.
    refused(serverAnswers(forged + "\nx", real), "more after it");
    refused(serverAnswers(forged + "\n\x1b[0m", real), "more after it");
    // The forged line alone, from a command that failed: nexus-server missing (127), or one that crashed.
    for (int code : {127, 126, 1}) {
        refused([&](const Command&, int) {
            return result(CommandResult::End::Exited, code, forged + "\n", "zsh:1: command not found: nexus-server\n");
        }, "is not taken");
    }
    refused([&](const Command& c, int) {
        return result(CommandResult::End::Signaled, 11, forged + "\n" + withNonce(real, nonceOf(c)) + "\n", "");
    }, "is not taken");
    // Exit 127 even with a line that carries the nonce: a command that did not succeed is never taken.
    refused(serverAnswers("", real, 127), "is not taken");
    // The forged line alone, from a command that exited 0 (a server stopped before it printed, or a login file that
    // ended the shell): it has no nonce.
    refused([&](const Command&, int) { return result(CommandResult::End::Exited, 0, forged + "\n", ""); },
        "without this window's nonce");
    // A server from before the nonce: a whole, lone line without one; what to do is said.
    refused([&](const Command&, int) { return result(CommandResult::End::Exited, 0, "motd\n" + real + "\n", ""); },
        "update it");
    // A wrong nonce: not this request's answer.
    refused([&](const Command&, int) {
        return result(CommandResult::End::Exited, 0, withNonce(real, std::string(kNonceDigits, '0')) + "\n", "");
    }, "does not carry this window's nonce");
    refused([&](const Command& c, int) {   // the nonce of a request before, say, with one digit changed
        std::string other = nonceOf(c);
        other[kNonceDigits - 1] = other[kNonceDigits - 1] == 'f' ? 'e' : 'f';
        return result(CommandResult::End::Exited, 0, withNonce(real, other) + "\n", "");
    }, "does not carry this window's nonce");
    // Nothing after the line, and the line whole: more output after it, or no newline at its end.
    refused([&](const Command& c, int) {
        return result(CommandResult::End::Exited, 0, withNonce(real, nonceOf(c)) + "\nbye\n", "");
    }, "more after it");
    refused([&](const Command& c, int) {
        return result(CommandResult::End::Exited, 0, withNonce(real, nonceOf(c)), "");
    }, "more after it");
    // A line that only mentions it, and does not parse, is not a second one.
    Connect c;
    std::string why;
    CHECK(bootstrap(b, serverAnswers("echo NEXUS CONNECT\n", real), &c, &why));
    CHECK(c.port == "60001" && c.key == kKey);
}

// nexus-server new's end: the nonce it reads on its standard input, and its line with it.
void server_reads_and_echoes_the_nonce() {
    const std::string n = "0123456789abcdef0123456789abcdef";
    CHECK(nonceUsable(n) && !nonceUsable("") && !nonceUsable(n.substr(1)) && !nonceUsable(n + "0") &&
          !nonceUsable("0123456789ABCDEF0123456789ABCDEF") && !nonceUsable("0123456789abcdef0123456789abcdeg"));
    const std::string made = makeNonce();
    CHECK(nonceUsable(made) && made != makeNonce());
    std::string nonce;
    std::string why;
    CHECK(nonceFromInput(n + "\n", &nonce, &why) && nonce == n);
    CHECK(nonceFromInput(n, &nonce, &why) && nonce == n);              // the end, with no newline
    CHECK(nonceFromInput(n + "\r\n", &nonce, &why) && nonce == n);
    for (const std::string& bad : {std::string(), std::string("\n"), n.substr(1) + "\n", n + "0\n", " " + n + "\n",
            std::string(100, 'a'), std::string("0123456789ABCDEF0123456789ABCDEF\n")}) {
        CHECK(!nonceFromInput(bad, &nonce, &why) && nonce.empty() && !why.empty());
        CHECK(why.find(n) == std::string::npos);
    }
    // The line with it, which reads back; a window from before the nonce sent none and gets the line as it was.
    const std::string line = connectLine("60001", kKey, 4, sync::helloText(sync::kHello));
    CHECK(withNonce(line, "") == line);
    CHECK(withNonce(line, n) == line + " nonce " + n);
    Connect c;
    CHECK(parseConnect(withNonce(line, n), &c) && c.nonce == n && c.port == "60001" && c.key == kKey && c.format == 4 &&
          c.hello == sync::kHello);
    CHECK(parseConnect(withNonce(connectLine("60001", kKey), n), &c) && c.nonce == n && c.format == 1);
    CHECK(parseConnect(line, &c) && c.nonce.empty());
    for (const std::string& bad : {line + " nonce", line + " nonce ", line + " nonce " + n.substr(1),
            line + " nonce " + n + " ", line + " nonce " + n + "x", line + " nonce 0123456789ABCDEF0123456789ABCDEF",
            line + "  nonce " + n, line + " nonce " + n + " nonce " + n}) {
        CHECK(!parseConnect(bad, &c));
    }
}

void bootstrap_failures_say_why_without_key() {
    Bootstrap b;
    b.host = "studio";
    Connect c;
    std::string why;
    auto notFound = [](const Command&, int) {
        return result(CommandResult::End::Exited, 127, "", "zsh:1: command not found: nexus-server\n");
    };
    CHECK(!bootstrap(b, notFound, &c, &why));
    CHECK(why.find("command not found: nexus-server") != std::string::npos);
    CHECK(why.find("~/.local/bin") != std::string::npos);
    auto refused = [](const Command&, int) {
        return result(CommandResult::End::Exited, 255, "", "ssh: connect to host studio port 22: Connection refused\n");
    };
    CHECK(!bootstrap(b, refused, &c, &why));
    CHECK(why.find("Connection refused") != std::string::npos && why.find("password") != std::string::npos);
    // a CONNECT line that does not parse may hold a key: it is never quoted
    auto malformed = [](const Command&, int) {
        return result(CommandResult::End::Exited, 0, "NEXUS CONNECT 60001 " + std::string(kKey) + "XYZ\n", "");
    };
    CHECK(!bootstrap(b, malformed, &c, &why));
    CHECK(why.find(kKey) == std::string::npos);
    CHECK(why.find("does not parse") != std::string::npos);
    auto timeout = [](const Command&, int) { return result(CommandResult::End::TimedOut, 0, "", ""); };
    CHECK(!bootstrap(b, timeout, &c, &why));
    CHECK(why.find("did not finish in time") != std::string::npos);
}

// A server that does not start is said in plain words: the command it ran and what it printed, never the environment
// the window states to it (NEXUS_HELLO's value, the format, the address), nor the login shell's line around it. The
// cold run, 2026-12-02: the window started with SHELL unset showed the whole `sh -c exec "$SHELL" ... env
// NEXUS_HELLO=<hex> ...` line. A shell that echoes the line back has the Hello's value cut from what is quoted.
void bootstrap_failures_never_show_the_environment() {
    const std::string hello = sync::helloText(sync::kWindowHello);
    CHECK(!hello.empty());
    for (const bool local : {true, false}) {
        Bootstrap b;
        b.host = local ? "localhost" : "studio";
        b.local = local;
        b.udpAddress = "127.0.0.1";
        Connect c;
        std::string why;
        auto noShell = [](const Command&, int) {
            return result(CommandResult::End::Exited, 127, "", "sh: 1: exec: : not found\n");
        };
        CHECK(!bootstrap(b, noShell, &c, &why));
        CHECK(why.find("the server did not start") == 0);
        CHECK(why.find("`nexus-server new`") != std::string::npos);
        CHECK(why.find("exec: : not found") != std::string::npos);
        CHECK(why.find(hello) == std::string::npos);
        for (const char* hidden : {"NEXUS_HELLO", "NEXUS_STATE_FORMAT", "NEXUS_UDP_ADDRESS", "NEXUS_CONNECT_NONCE",
                "$SHELL", "sh -c", "env "})
            if (why.find(hidden) != std::string::npos) {
                std::fprintf(stderr, "%s: \"%s\" shown in: %s\n", local ? "local" : "ssh", hidden, why.c_str());
                ++failures;
            }
        CHECK(why.find(local ? "SHELL names your login shell" : "install nexus-server on studio") != std::string::npos);
        auto echoes = [&](const Command& command, int) {
            return result(CommandResult::End::Exited, 1, "", "zsh: no such file: " + command.arguments.back() + "\n");
        };
        CHECK(!bootstrap(b, echoes, &c, &why));
        CHECK(why.find(hello) == std::string::npos && why.find("the server did not start") == 0);
    }
    // The command's own words are shown; a leading env and its assignments (a mock's server command) are not.
    Bootstrap mock;
    mock.host = "h";
    std::string why;
    CHECK(serverCommandWords("/usr/bin/env HOME=/m/home /b/nexus-server new --dir /m/server", &mock.command, &why));
    const Command shown = bootstrapCommand(mock);
    CHECK(shown.shown.find("`/b/nexus-server new --dir /m/server`") != std::string::npos);
    CHECK(shown.shown.find("HOME=") == std::string::npos && shown.shown.find("env") == std::string::npos);
}

void resolve_host_uses_ssh_hostname() {
    Bootstrap b;
    b.host = "studio";
    std::vector<std::string> args;
    auto run = [&](const Command& c, int) {
        args = c.arguments;
        return result(CommandResult::End::Exited, 0, "user someone\nhostname 127.0.0.1\nport 22\n", "");
    };
    std::string ip;
    std::string why;
    CHECK(resolveHost(b, run, &ip, &why));
    CHECK(ip == "127.0.0.1");
    CHECK((args == std::vector<std::string>{"-G", "--", "studio"}));
    auto broken = [](const Command&, int) { return result(CommandResult::End::Exited, 255, "", "bad config\n"); };
    CHECK(!resolveHost(b, broken, &ip, &why));
    CHECK(why.find("bad config") != std::string::npos);
}

// A host ssh would read as one of its own options, or that is not one word, is refused before ssh runs; the host
// always follows ssh's "--", so nothing after it is read as an option either.
void a_host_is_never_an_ssh_option() {
    std::string why;
    CHECK(sshHostUsable("studio", &why) && sshHostUsable("me@mac.tail-net.ts.net", &why) && sshHostUsable("[::1]", &why));
    for (const char* bad : {"", "-oProxyCommand=x", "-G", "a b", "a\tb", "a\nb", "a\x7f"}) {
        CHECK(!sshHostUsable(bad, &why));
        CHECK(!why.empty());
    }
    int runs = 0;
    auto run = [&](const Command&, int) {
        ++runs;
        return result(CommandResult::End::Exited, 0, "hostname 127.0.0.1\n", "");
    };
    Bootstrap b;
    b.host = "-oProxyCommand=x";
    std::string ip;
    Connect connect;
    CHECK(!resolveHost(b, run, &ip, &why));
    CHECK(!bootstrap(b, run, &connect, &why));
    CHECK(runs == 0);
    CHECK(why.find("cannot start with -") != std::string::npos);
}

// The server's paths: --dir moves its own files, never the logins, which stay under HOME where the drivers read them
// (the sign-in check reads paths.accounts).
void server_logins_stay_under_home() {
    ::setenv("HOME", "/h/", 1);
    server::Paths p;
    std::string why;
    CHECK(server::paths("", &p, &why));
    CHECK(p.dir == "/h/.nexus/server" && p.accounts == "/h/.nexus/server/accounts");
    CHECK(server::paths("/t/other", &p, &why));
    CHECK(p.dir == "/t/other" && p.drivers == "/t/other/drivers" && p.accounts == "/h/.nexus/server/accounts");
}

void version_helpers_and_client_hello_version() {
    // plistShortVersion extracts CFBundleShortVersionString, trims whitespace, and rejects malformed XML/control bytes.
    const std::string plist =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<plist version=\"1.0\"><dict>\n"
        "  <key>CFBundleName</key><string>Nexus</string>\n"
        "  <key>CFBundleShortVersionString</key>\n  <string> 1.0.27 </string>\n"
        "</dict></plist>\n";
    CHECK(server::plistShortVersion(plist) == "1.0.27");
    CHECK(server::plistShortVersion("<plist><dict><key>CFBundleName</key><string>Nexus</string></dict></plist>").empty());
    CHECK(server::plistShortVersion(
              "<plist><dict><key>CFBundleShortVersionString</key><integer>1</integer><string>2.0</string></dict></plist>")
              .empty());
    CHECK(server::plistShortVersion(
              "<plist><dict><key>CFBundleShortVersionString</key><string>1.0\x01</string></dict></plist>")
              .empty());
    CHECK(server::plistShortVersion(
              "<plist><dict><key>CFBundleShortVersionString</key><string>1.0<tag></string></dict></plist>")
              .empty());

    // Hello.version travels through Client newRequest / parseNewRequest.
    server::Client c;
    c.id = "macbook-main";
    c.next = 3;
    c.format = sync::kStateFormat;
    c.hasHello = true;
    c.hello = sync::Hello{sync::kStateFormat, sync::kOldestServer, sync::kSchemaBuild, "1.0.27"};
    server::Client parsed;
    CHECK(server::parseNewRequest(server::newRequest(c), &parsed));
    CHECK(parsed.hasHello && parsed.hello.version == "1.0.27");

    // formatVersionReply covers connected links (known and pre-1.0.27), none connected, swapped last-seen, and Nexus.app.
    CHECK(server::formatVersionReply("1.0.27", "", "", {{"win-1", "1.0.27"}, {"legacy", ""}}, {}, "") ==
          "server: 1.0.27 (build none)\n"
          "client: 1.0.27 (win-1), unknown (before 1.0.27) (legacy)");
    CHECK(server::formatVersionReply("1.0.27", "abc123", "deadbeef", {}, {{"win-1", "1.0.26"}}, "1.0.27") ==
          "server: 1.0.27 (build abc123, commit deadbeef)\n"
          "client: none connected (last before swap: 1.0.26 (win-1)); installed Nexus.app 1.0.27");
    CHECK(server::formatVersionReply("1.0.27", "", "", {}, {}, "") ==
          "server: 1.0.27 (build none)\n"
          "client: none connected");

    // BUG-10: processStartUnixSeconds and housePidMatches verify child start times against housekeeping.status.
    const auto selfStart = server::processStartUnixSeconds(::getpid());
    CHECK(selfStart.has_value() && *selfStart > 1'500'000'000);
    CHECK(server::housePidMatches(1700000000, 1700000002));
    CHECK(!server::housePidMatches(1700000000, 1700000120));
    CHECK(!server::housePidMatches(0, 1700000000));
}

struct Case {
    const char* name;
    void (*fn)();
};

const Case kCases[] = {
    {"connect_line_roundtrip", connect_line_roundtrip},
    {"new_request_states_the_format", new_request_states_the_format},
    {"new_request_names_the_udp_address", new_request_names_the_udp_address},
    {"connect_line_refusals", connect_line_refusals},
    {"remote_line_quotes_each_word", remote_line_quotes_each_word},
    {"bootstrap_command_shape", bootstrap_command_shape},
    {"server_command_words", server_command_words},
    {"bootstrap_command_reconnect", bootstrap_command_reconnect},
    {"bootstrap_command_local", bootstrap_command_local},
    {"bootstrap_reads_connect_line", bootstrap_reads_connect_line},
    {"mobile_bootstrap_reports_the_step", mobile_bootstrap_reports_the_step},
    {"mobile_bootstrap_refuses_unbound_line_briefly", mobile_bootstrap_refuses_unbound_line_briefly},
    {"bootstrap_takes_only_its_own_line", bootstrap_takes_only_its_own_line},
    {"server_reads_and_echoes_the_nonce", server_reads_and_echoes_the_nonce},
    {"bootstrap_failures_say_why_without_key", bootstrap_failures_say_why_without_key},
    {"bootstrap_failures_never_show_the_environment", bootstrap_failures_never_show_the_environment},
    {"resolve_host_uses_ssh_hostname", resolve_host_uses_ssh_hostname},
    {"a_host_is_never_an_ssh_option", a_host_is_never_an_ssh_option},
    {"server_logins_stay_under_home", server_logins_stay_under_home},
    {"version_helpers_and_client_hello_version", version_helpers_and_client_hello_version},
};

} // namespace

int main(int argc, char** argv) {
    std::size_t ran = 0;
    for (const Case& c : kCases) {
        if (argc == 2 && std::strcmp(argv[1], c.name) != 0)
            continue;
        const int before = failures;
        c.fn();
        std::printf("%s %s\n", failures == before ? "ok  " : "FAIL", c.name);
        ++ran;
    }
    if (ran == 0) {
        std::fprintf(stderr, "link_unit: no case named %s\n", argc == 2 ? argv[1] : "");
        return 2;
    }
    return failures == 0 ? 0 : 1;
}
