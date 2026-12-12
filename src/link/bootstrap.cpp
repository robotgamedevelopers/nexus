#include "link/bootstrap.h"

#include "sync/server_command.h"

#include "prng.h"

#include <arpa/inet.h>
#include <netdb.h>
#include <sys/socket.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <sstream>

namespace nexus::link {

namespace {

const char kConnect[] = "NEXUS CONNECT ";

std::string quoted(const std::string& word) {
    std::string out = "'";
    for (char c : word) {
        if (c == '\'')
            out += "'\\''";
        else
            out += c;
    }
    return out + "'";
}

bool base64Char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '+' || c == '/';
}

// The last non-empty line of `text`, trimmed: ssh's own error, or the remote command's.
std::string lastLine(const std::string& text) {
    std::istringstream in(text);
    std::string line;
    std::string last;
    while (std::getline(in, line)) {
        while (!line.empty() && std::isspace(static_cast<unsigned char>(line.back())))
            line.pop_back();
        if (!line.empty())
            last = line;
    }
    return last;
}

std::string ended(const CommandResult& r) {
    switch (r.end) {
        case CommandResult::End::NotFound: return "was not found";
        case CommandResult::End::NotStarted: return "could not start";
        case CommandResult::End::TimedOut: return "did not finish in time and was stopped";
        case CommandResult::End::Signaled: return "was ended by signal " + std::to_string(r.code);
        case CommandResult::End::Exited: return "exited with status " + std::to_string(r.code);
    }
    return "ended";
}

} // namespace

bool nonceUsable(std::string_view nonce) {
    return nonce.size() == kNonceDigits &&
        std::all_of(nonce.begin(), nonce.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

std::string makeNonce() {
    unsigned char bytes[kNonceDigits / 2];
    PRNG().fill(bytes, sizeof bytes);   // /dev/urandom, as the session key's own (mosh's crypto/prng.h); throws on failure
    static const char kHex[] = "0123456789abcdef";
    std::string nonce;
    for (unsigned char b : bytes) {
        nonce += kHex[b >> 4];
        nonce += kHex[b & 15];
    }
    std::fill(std::begin(bytes), std::end(bytes), 0);
    return nonce;
}

bool nonceFromInput(std::string_view input, std::string* nonce, std::string* why) {
    nonce->clear();
    std::string_view line = input.substr(0, std::min(input.size(), kNonceMaxInput));
    const std::size_t newline = line.find('\n');
    if (newline != std::string_view::npos) {
        line = line.substr(0, newline);
    } else if (input.size() > kNonceMaxInput) {
        *why = "the nonce on standard input is longer than a nonce";
        return false;
    }
    if (!line.empty() && line.back() == '\r')
        line.remove_suffix(1);
    if (line.empty()) {
        *why = "no nonce came on standard input";
        return false;
    }
    if (!nonceUsable(line)) {
        *why = "the nonce on standard input is not " + std::to_string(kNonceDigits) + " lowercase hex digits";
        return false;
    }
    *nonce = std::string(line);
    return true;
}

std::string withNonce(const std::string& line, const std::string& nonce) {
    return nonce.empty() ? line : line + " nonce " + nonce;
}

std::string connectLine(const std::string& port, const std::string& key, std::uint32_t format,
                        const std::string& hello) {
    return kConnect + port + " " + key + (format == 0 ? std::string() : " format " + std::to_string(format)) +
        (hello.empty() ? std::string() : " hello " + hello);
}

bool parseConnect(const std::string& whole, Connect* out) {
    if (whole.compare(0, sizeof(kConnect) - 1, kConnect) != 0)
        return false;
    // The window's nonce, last when the line has one: no field before it holds a space or the word (a Hello is hex).
    std::string line = whole;
    std::string nonce;
    const char kNonceWord[] = " nonce ";
    if (const std::size_t at = line.rfind(kNonceWord); at != std::string::npos) {
        nonce = line.substr(at + sizeof(kNonceWord) - 1);
        if (!nonceUsable(nonce))
            return false;
        line.resize(at);
    }
    const std::string rest = line.substr(sizeof(kConnect) - 1);
    const std::size_t space = rest.find(' ');
    if (space == std::string::npos)
        return false;
    const std::string port = rest.substr(0, space);
    std::string key = rest.substr(space + 1);
    std::uint32_t format = 1;
    sync::Hello hello = sync::statedFormat(1);
    bool helloStated = false;
    const std::size_t stated = key.find(' ');
    if (stated != std::string::npos) {
        std::string tail = key.substr(stated + 1);
        key.resize(stated);
        const char kFormat[] = "format ";
        if (tail.compare(0, sizeof(kFormat) - 1, kFormat) != 0) {
            return false;
        }
        std::string number = tail.substr(sizeof(kFormat) - 1);
        const std::size_t after = number.find(' ');
        if (after != std::string::npos) {
            const std::string more = number.substr(after + 1);
            number.resize(after);
            const char kHelloWord[] = "hello ";
            std::string why;
            if (more.compare(0, sizeof(kHelloWord) - 1, kHelloWord) != 0 ||
                    !sync::readHello(more.substr(sizeof(kHelloWord) - 1), &hello, &why)) {
                return false;
            }
            helloStated = true;
        }
        if (number.empty() || number.size() > 9 || number[0] == '0' ||
                number.find_first_not_of("0123456789") != std::string::npos) {
            return false;
        }
        format = static_cast<std::uint32_t>(std::stoul(number));
    }
    if (!helloStated) {
        hello = sync::statedFormat(format);
    }
    if (port.empty() || port.size() > 5 || port[0] == '0')
        return false;
    for (char c : port) {
        if (!std::isdigit(static_cast<unsigned char>(c)))
            return false;
    }
    if (std::stoi(port) > 65535)
        return false;
    if (key.size() != 22)
        return false;
    for (char c : key) {
        if (!base64Char(c))
            return false;
    }
    if (out != nullptr)
        *out = Connect{port, key, format, hello, nonce};
    return true;
}

bool statesHello(const Bootstrap& b, sync::Hello* out) {
    if (b.stateFormat < sync::kHelloFormat) {
        return false;
    }
    *out = b.stateFormat == sync::kStateFormat ? sync::kWindowHello : sync::Hello{b.stateFormat, 1, 0};
    if (b.uiBundle && b.stateFormat == sync::kStateFormat) {
        out->capabilities += out->capabilities.empty() ? sync::kCapUiBundle : std::string(" ") + sync::kCapUiBundle;
        out->uiBundle = *b.uiBundle;
    }
    return true;
}

bool serverCommandWords(const std::string& text, std::vector<std::string>* words, std::string* why) {
    return sync::splitServerCommandWords(text, words, why);
}

namespace {
std::string shellLine(const char* shell, const std::vector<std::string>& command) {
    std::string inner;
    for (const std::string& w : command)
        inner += (inner.empty() ? "" : " ") + quoted(w);
    return std::string("exec ") + shell + " -l -c " + quoted(inner);
}
} // namespace

std::string remoteLine(const std::vector<std::string>& command) { return shellLine("\"$SHELL\"", command); }

std::string localLine(const std::vector<std::string>& command) {
    return shellLine("\"${SHELL:-/bin/sh}\"", command);
}

Command bootstrapCommand(const Bootstrap& b) {
    std::vector<std::string> variables;
    if (b.stateFormat != 0) {
        variables.push_back(std::string(sync::kStateFormatVariable) + "=" + std::to_string(b.stateFormat));
    }
    sync::Hello hello;
    if (statesHello(b, &hello)) {
        variables.push_back(std::string(sync::kHelloVariable) + "=" + sync::helloText(hello));
    }
    if (b.askRunning) {
        variables.push_back(std::string(kAskRunningVariable) + "=1");
    }
    if (!b.udpAddress.empty()) {
        variables.push_back(std::string(kUdpAddressVariable) + "=" + b.udpAddress);
    }
    // Where the nonce is, never the nonce: it goes on standard input (bootstrap), which neither ps nor the line shows.
    variables.push_back(std::string(kNonceVariable) + "=" + kNonceOnStdin);
    std::vector<std::string> command;
    if (!variables.empty()) {
        command = {"env"};
        command.insert(command.end(), variables.begin(), variables.end());
    }
    command.insert(command.end(), b.command.begin(), b.command.end());
    if (!b.client.empty()) {
        command.insert(command.end(), {"--client", b.client, "--next", std::to_string(b.next)});
    }
    const std::string line = b.local ? localLine(command) : remoteLine(command);
    // What a message names: the server's command alone, never the environment it runs under (NEXUS_HELLO and the rest
    // are the window's to state, not the person's to read) nor the login shell's line around it.
    std::string words;
    bool leading = true;
    for (const std::string& w : b.command) {
        const bool env = w == "env" || (w.size() > 4 && w.compare(w.size() - 4, 4, "/env") == 0);
        if (leading && (env || (w.find('=') != std::string::npos && w.front() != '-'))) continue;
        leading = false;
        words += (words.empty() ? "" : " ") + w;
    }
    Command c;
    if (b.local) {
        c.program = "/bin/sh";
        c.arguments = {"-c", line};
        c.shown = "`" + words + "` (on this machine, in the login shell SHELL names)";
        return c;
    }
    c.program = b.ssh;
    c.arguments = {"-T", "-o", "BatchMode=yes", "-o", "ConnectTimeout=10", "--", b.host, line};
    c.shown = "`" + words + "` (on " + b.host + ", over ssh)";
    return c;
}

bool udpAddressUsable(std::string_view address) {
    if (address.empty() || address.size() >= INET6_ADDRSTRLEN || address.find('%') != std::string_view::npos)
        return false;
    const std::string text(address);
    unsigned char bytes[sizeof(in6_addr)];
    return inet_pton(AF_INET, text.c_str(), bytes) == 1 || inet_pton(AF_INET6, text.c_str(), bytes) == 1;
}

bool sshHostUsable(std::string_view host, std::string* why) {
    if (host.empty()) {
        *why = "there is no server host";
        return false;
    }
    if (host.front() == '-') {
        *why = "the server host cannot start with -";
        return false;
    }
    for (const char ch : host) {
        if (static_cast<unsigned char>(ch) <= 0x20 || ch == 0x7f) {
            *why = "the server host is one word, with no spaces or control characters";
            return false;
        }
    }
    return true;
}

std::string bootstrapDiagnostic(const CommandResult& r) {
    // Only local captions and numeric status. Even stderr may quote a command, address or key.
    std::string text = "bootstrap " + ended(r);
    if (!r.failureLine.empty()) text += ": " + r.failureLine;
    else text += r.out.find("NEXUS CONNECT") == std::string::npos ? ": no CONNECT line" : ": invalid CONNECT line";
    if (r.failureCode) text += " (handshake error " + std::to_string(*r.failureCode) + ")";
    return text;
}

bool bootstrap(const Bootstrap& b, const CommandRunner& run, Connect* out, std::string* why, bool brief) {
    if (!b.local && !sshHostUsable(b.host, why)) {
        if (brief) *why = "Check the server address.";
        return false;
    }
    Command c = bootstrapCommand(b);
    const std::string nonce = makeNonce();
    c.input = nonce + "\n";
    const CommandResult r = run(c, b.timeoutSeconds);
    c.input.assign(c.input.size(), '\0');
    *out = Connect{};
    // The line is taken only when it is bound to this request (audit r2, identity). The command runs through the login
    // shell, so whatever a login file prints comes before nexus-server new's own line: such text can print a line of
    // its own, or end without a newline so that the server's line is glued onto it and no longer parses, or stand alone
    // when nexus-server is missing or fails. So: the command must have exited 0; its output must end with the CONNECT
    // line, whole (from a line's start to the final newline, nothing after it), and hold no other; and the line must
    // carry the nonce this window wrote on the command's standard input, which nothing printed before the server ran
    // can know.
    const bool exited = r.end == CommandResult::End::Exited && r.code == 0;
    std::istringstream lines(r.out);
    std::string line;
    std::string last;
    std::size_t found = 0;
    Connect connect;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (Connect parsed; parseConnect(line, &parsed) && found++ == 0)
            connect = std::move(parsed);
        last = line;
    }
    const bool lastIsConnect = !r.out.empty() && r.out.back() == '\n' && parseConnect(last, nullptr);
    const std::string from = b.local ? std::string("this machine's") : b.host + "'s";
    auto scrub = [&](std::string* text) {
        text->assign(text->size(), '\0');
    };
    // A refusal of a command that exited 0. A phone gets the short caption for the step (see brief below), and the log a
    // local reason: neither quotes the command, the host, the key or the nonce.
    auto refuse = [&](std::string full, const char* reason, const char* caption) {
        scrub(&connect.key);
        if (brief) {
            std::fprintf(stderr, "nexus: bootstrap %s: CONNECT line refused (%s)\n", ended(r).c_str(), reason);
            *why = caption;
        } else {
            *why = std::move(full);
        }
        return false;
    };
    if (exited && found > 1) {
        // Neither line is quoted: each holds a key.
        return refuse("the server did not start: " + c.shown + " printed more than one CONNECT line, so which is the "
            "server's cannot be told; a login file of " + from + " shell may print one: refused",
            "more than one", "The server sent an invalid reply.");
    }
    if (exited && found == 1 && !lastIsConnect) {
        return refuse("the server did not start: " + c.shown + " printed its CONNECT line with more after it, or a line "
            "before it with no newline at its end; nexus-server new prints its line last and whole, and a login file of " +
            from + " shell may print the rest: refused", "not last and whole", "The server sent an invalid reply.");
    }
    if (exited && found == 1 && connect.nonce.empty()) {
        return refuse("the server did not start: " + c.shown + " printed a CONNECT line without this window's nonce: "
            "nexus-server on " + (b.local ? std::string("this machine") : b.host) + " is from before the nonce (update "
            "it), or the line is not the server's: refused", "no nonce", "Update nexus-server on the server.");
    }
    if (exited && found == 1) {
        // Compared in full, whatever differs first: how far a wrong one matched says nothing.
        unsigned char differs = 0;
        for (std::size_t i = 0; i < kNonceDigits; ++i)
            differs |= static_cast<unsigned char>(connect.nonce[i] ^ nonce[i]);
        if (differs != 0) {
            return refuse("the server did not start: " + c.shown + " printed a CONNECT line that does not carry this "
                "window's nonce, so it is not the answer to this request; a login file of " + from + " shell may "
                "print one: refused", "wrong nonce", "The server sent an invalid reply.");
        }
        *out = std::move(connect);
        return true;
    }
    scrub(&connect.key);
    // Standard output is quoted only when nothing in it looks like a CONNECT line, which could hold a key.
    const bool malformed = r.out.find("NEXUS CONNECT") != std::string::npos;
    std::string err = lastLine(r.err);
    if (err.empty() && !malformed)
        err = lastLine(r.out);
    // The desktop diagnostic includes the command, host and last output line. A phone needs the
    // failing step instead. Only the protocol's update instruction passes through unchanged.
    if (brief && sync::refusalIn(err).empty()) {
        std::fprintf(stderr, "nexus: %s\n", bootstrapDiagnostic(r).c_str());
        if (!r.failureLine.empty()) *why = r.failureLine;
        else if (r.end == CommandResult::End::TimedOut) *why = "The server took too long to answer.";
        else if (malformed) *why = "The server sent an invalid reply.";
        else if (r.end == CommandResult::End::Exited && r.code == 127) *why = "The server command was not found.";
        else *why = "The server did not start.";
        return false;
    }
    // A command that did not exit 0 is not taken, whatever it printed: a login file's line stands alone when
    // nexus-server is missing or fails.
    *why = "the server did not start: " + c.shown + " " + ended(r) +
        (found != 0 ? " (a CONNECT line from a command that did not succeed is not taken)" :
         malformed ? " with a CONNECT line that does not parse" : " without a CONNECT line") +
        (err.empty() ? "" : ": " + err);
    if (r.end == CommandResult::End::Exited && (r.code == 127 || r.code == 126) && b.local)
        *why += "; start the window where SHELL names your login shell, and install nexus-server where that shell "
                "finds it (~/.local/bin)";
    else if (r.end == CommandResult::End::Exited && r.code == 127)
        *why += "; install nexus-server on " + b.host + " where its login shell finds it (~/.local/bin)";
    else if (r.end == CommandResult::End::Exited && r.code == 255 && !b.local)
        *why += "; check that `ssh " + b.host + "` works without a password prompt";
    // What the command printed is quoted, and a shell may echo its own line in it: the Hello stated is never shown.
    if (sync::Hello hello; statesHello(b, &hello)) {
        const std::string stated = sync::helloText(hello);
        for (std::size_t at = 0; !stated.empty() && (at = why->find(stated, at)) != std::string::npos;)
            why->replace(at, stated.size(), "...");
    }
    for (std::size_t at = 0; (at = why->find(nonce, at)) != std::string::npos;)
        why->replace(at, nonce.size(), "...");
    return false;
}

bool resolveHost(const Bootstrap& b, const CommandRunner& run, std::string* ip, std::string* why) {
    if (!sshHostUsable(b.host, why))
        return false;
    Command c;
    c.program = b.ssh;
    c.arguments = {"-G", "--", b.host};
    c.shown = b.ssh + " -G " + b.host;
    const CommandResult r = run(c, 10);
    std::string name;
    if (r.end == CommandResult::End::Exited && r.code == 0) {
        std::istringstream lines(r.out);
        std::string line;
        while (std::getline(lines, line)) {
            if (line.compare(0, 9, "hostname ") == 0) {
                name = line.substr(9);
                break;
            }
        }
    }
    if (name.empty()) {
        *why = "`" + c.shown + "` " + ended(r) + " without the host's name: " + lastLine(r.err);
        return false;
    }
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* res = nullptr;
    const int rc = getaddrinfo(name.c_str(), nullptr, &hints, &res);
    if (rc != 0 || res == nullptr) {
        *why = "cannot resolve " + name + " (" + b.host + "): " + gai_strerror(rc);
        return false;
    }
    const addrinfo* pick = res;
    for (const addrinfo* a = res; a != nullptr; a = a->ai_next) {
        if (a->ai_family == AF_INET) {
            pick = a;
            break;
        }
    }
    char host[NI_MAXHOST];
    const int nrc = getnameinfo(pick->ai_addr, pick->ai_addrlen, host, sizeof host, nullptr, 0, NI_NUMERICHOST);
    freeaddrinfo(res);
    if (nrc != 0) {
        *why = "cannot print the address of " + name + ": " + gai_strerror(nrc);
        return false;
    }
    *ip = host;
    return true;
}

} // namespace nexus::link
