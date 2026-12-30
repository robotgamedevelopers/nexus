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

NovaBusSend built(const OutboundMail& mail, bool prefixed) {
    NovaBusSend s;
    check(nova_bus_send(mail, prefixed, s).ok, "the command is built");
    return s;
}

void test_command() {
    std::printf("-- command\n");
    check(kPrefixedBusNamesDefault == false, "bare --as <ai> is the default");
    check(outside_bus_name("emma") == "emma" && outside_bus_name("emma", true) == "nexus/emma",
          "outside_bus_name defaults to bare <ai>");
    check(outside_bus_as("emma") == std::vector<std::string>{"--as", "emma"} &&
              outside_bus_as("emma", true) == std::vector<std::string>{"--as", "nexus/emma", "--nexus-server"},
          "outside_bus_as defaults to bare --as <ai>");
    NovaBusSend def_send;
    check(nova_bus_send(kMail, def_send).ok, "2-arg nova_bus_send uses bare default");
    const NovaBusSend bare = built(kMail, false);
    check(def_send.args == bare.args && def_send.stdin_text == bare.stdin_text,
          "2-arg nova_bus_send matches bare --as <ai>");
    check(outside_bus_stream_ms("1796000000000-0") == std::optional<std::uint64_t>{1796000000000ull} &&
              !outside_bus_stream_ms("not-an-id").has_value(),
          "outside_bus_stream_ms parses Redis stream timestamp");
    check(outside_bus_sent_line(1796000000000ull) == "Sent: 2026-11-30T00:53:20Z" &&
              outside_bus_sent_line(0) == "Sent: at a time not known",
          "outside_bus_sent_line formats UTC and unknown timestamp");
    check(bare.args == std::vector<std::string>{"send", "--as", "emma", "--to", "rowan-code", "--", "hello there", "-"},
          "bare names: send --as <ai> --to <to> -- <subject> -, as v1");
    check(bare.stdin_text == "line one\nline two\n", "the body on standard input, with a newline");
    const NovaBusSend prefixed = built(kMail, true);
    check(prefixed.args == std::vector<std::string>{"send", "--as", "nexus/emma", "--nexus-server", "--to",
                                                     "rowan-code", "--", "hello there", "-"},
          "prefixed names: --as nexus/<ai> --nexus-server, as v1 outsideBusAs");
    OutboundMail re = kMail;
    re.reply_to = "1796003830024-0";
    const NovaBusSend with_re = built(re, false);
    check(with_re.args == std::vector<std::string>{"send", "--as", "emma", "--to", "rowan-code", "--re",
                                                    "1796003830024-0", "--", "hello there", "-"},
          "an outside reply id goes as --re");
    re.reply_to = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4.7";
    check(built(re, false).args.size() == bare.args.size(), "a v2 id is never passed as --re");
    OutboundMail dashy = kMail;
    dashy.subject = "--to someone-else";
    const NovaBusSend d = built(dashy, false);
    check(d.args[d.args.size() - 3] == "--" && d.args[d.args.size() - 2] == "--to someone-else",
          "a subject that looks like a flag stays after --");
}

void test_names_refused() {
    std::printf("-- names_refused\n");
    for (const char* to : {"-rowan", "--re", "nexus/rowan", "two words", ""}) {
        OutboundMail m = kMail;
        m.endpoint = to;
        NovaBusSend s;
        const Status st = nova_bus_send(m, false, s);
        check(!st.ok && st.code == "bad_name" && s.args.empty(),
              "a recipient that is not a bus name, or reads as a flag, is refused (v1 hub.cpp sendBus)");
        check(st.message == "Name the recipient as an AI is named: letters, digits, '.', '_' and '-'. A name never "
                            "holds '/', but for nexus/<name>, an AI of this nexus.",
              "in v1's words, word for word");
    }
    OutboundMail m = kMail;
    m.from_ai = "-emma";
    NovaBusSend s;
    check(nova_bus_send(m, true, s).code == "bad_name", "a sender that reads as a flag is refused");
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
    test_names_refused();
    test_sorting();
    test_names_and_ids();
    std::printf("nova_bus_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
