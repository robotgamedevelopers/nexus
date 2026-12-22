// The bridge's transport, the half that runs nothing (app/bus/nova_bus.h): the nova-bus send command and how its end
// is sorted, against v1's relay (src/server/bus_relay.cpp BusRelay::command, outcome) at v1.0.80. Unit: no programs.
#include "nova_bus.h"

#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace nexus::app::bus;

int g_checks = 0;
int g_failed = 0;

void check(bool cond, const char* msg) {
    ++g_checks;
    if (!cond) {
        ++g_failed;
        std::fprintf(stderr, "CHECK FAILED: %s\n", msg);
    }
}

const OutboundMail kMail{"k", "rowan-code", "emma", "hello there", "line one\nline two", {}};

void test_command() {
    std::printf("-- command\n");
    const NovaBusSend bare = nova_bus_send(kMail, false);
    check(bare.args == std::vector<std::string>{"send", "--as", "emma", "--to", "rowan-code", "--", "hello there", "-"},
          "bare names: send --as <ai> --to <to> -- <subject> -, as v1");
    check(bare.stdin_text == "line one\nline two\n", "the body on standard input, with a newline");
    const NovaBusSend prefixed = nova_bus_send(kMail, true);
    check(prefixed.args == std::vector<std::string>{"send", "--as", "nexus/emma", "--nexus-server", "--to",
                                                     "rowan-code", "--", "hello there", "-"},
          "prefixed names: --as nexus/<ai> --nexus-server, as v1 outsideBusAs");
    OutboundMail re = kMail;
    re.reply_to = "1796003830024-0";
    const NovaBusSend with_re = nova_bus_send(re, false);
    check(with_re.args == std::vector<std::string>{"send", "--as", "emma", "--to", "rowan-code", "--re",
                                                    "1796003830024-0", "--", "hello there", "-"},
          "an outside reply id goes as --re");
    re.reply_to = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4.7";
    check(nova_bus_send(re, false).args.size() == bare.args.size(), "a v2 id is never passed as --re");
    OutboundMail dashy = kMail;
    dashy.subject = "--to someone-else";
    const NovaBusSend d = nova_bus_send(dashy, false);
    check(d.args[d.args.size() - 3] == "--" && d.args[d.args.size() - 2] == "--to someone-else",
          "a subject that looks like a flag stays after --");
}

NovaBusSendEnd exited(int code, std::string out = {}, std::string err = {}) {
    NovaBusSendEnd e;
    e.launched = true;
    e.exit_code = code;
    e.out = std::move(out);
    e.err = std::move(err);
    return e;
}

void test_sorting() {
    std::printf("-- sorting\n");
    RelayVerdict v = sort_nova_bus_send(kMail, exited(0, "rowan-code 1796003830024-0\n"));
    check(v.outcome == RelayOutcome::Relayed && v.words == "1796003830024-0", "exit 0: relayed, its id kept");
    v = sort_nova_bus_send(kMail, exited(0, "something else\n"));
    check(v.outcome == RelayOutcome::Relayed && v.words.empty(), "exit 0 with no id: relayed all the same");
    v = sort_nova_bus_send(kMail, exited(0, "rowan-code not-an-id\n"));
    check(v.outcome == RelayOutcome::Relayed && v.words.empty(), "an id not in the bus's shape is not kept");

    NovaBusSendEnd timed = exited(-1);
    timed.timed_out = true;
    v = sort_nova_bus_send(kMail, timed);
    check(v.outcome == RelayOutcome::Unknown && v.words == "it ran past 15 s", "a timeout is unknown, as v1");
    NovaBusSendEnd killed = exited(9);
    killed.signaled = true;
    v = sort_nova_bus_send(kMail, killed);
    check(v.outcome == RelayOutcome::Unknown && v.words == "it was stopped by signal 9", "a signal is unknown, as v1");

    NovaBusSendEnd none;
    v = sort_nova_bus_send(kMail, none);
    check(v.outcome == RelayOutcome::Refused && v.words == "the server could not run nova-secrets and nova-bus",
          "not started: refused, as v1");
    v = sort_nova_bus_send(kMail, exited(127));
    check(v.outcome == RelayOutcome::Refused && v.words == "the server could not run nova-secrets and nova-bus",
          "127: refused, as v1");
    v = sort_nova_bus_send(kMail, exited(1, {}, "debug noise\nnova-bus: no hook has ever read rowan-code\nmore\n"));
    check(v.outcome == RelayOutcome::Refused && v.words == "nova-bus: no hook has ever read rowan-code",
          "non-zero: refused, with nova-bus's own first line");
    v = sort_nova_bus_send(kMail, exited(1, {}, "SEND FAILED: connection refused\n"));
    check(v.outcome == RelayOutcome::Refused && v.words == "SEND FAILED: connection refused", "SEND FAILED is not sent");
    v = sort_nova_bus_send(kMail, exited(1, {}, "nova-bus send: unknown flag --nexus-server\n"));
    check(v.outcome == RelayOutcome::Refused && v.words.find("does not take --nexus-server") != std::string::npos,
          "an old nova-bus: named, as v1");
    v = sort_nova_bus_send(kMail, exited(3, {}, "token=abc123 leaked\n"));
    check(v.outcome == RelayOutcome::Refused && v.words == "nova-bus send exited 3",
          "no line of nova-bus's own: only the exit is passed on");
    v = sort_nova_bus_send(kMail, exited(1, {}, "nova-bus:\tbad\x01" + std::string(400, 'x') + "\n"));
    check(v.words.size() == 300 && v.words.find('\t') == std::string::npos && v.words.find('\x01') == std::string::npos,
          "one printable line of at most 300 bytes");
}

void test_names_and_ids() {
    std::printf("-- names_and_ids\n");
    check(bus_peer_name("rowan-code") && bus_peer_name("a.b_c-9") && bus_peer_name(std::string(128, 'a')),
          "outside names");
    check(!bus_peer_name("") && !bus_peer_name("nexus/rowan") && !bus_peer_name("a b") &&
              !bus_peer_name(std::string(129, 'a')),
          "not outside names");
    check(outside_bus_id("1796003830024-0") && outside_bus_id("1-2"), "outside ids");
    check(!outside_bus_id("") && !outside_bus_id("-1") && !outside_bus_id("1-") && !outside_bus_id("1-2-3") &&
              !outside_bus_id("12") && !outside_bus_id("1-a") && !outside_bus_id(std::string(63, '1') + "-1"),
          "not outside ids");
    check(outside_bus_name("emma", true) == "nexus/emma" && outside_bus_name("emma", false) == "emma",
          "the name a v2 AI goes by");
}

}  // namespace

int main() {
    test_command();
    test_sorting();
    test_names_and_ids();
    std::printf("nova_bus_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
