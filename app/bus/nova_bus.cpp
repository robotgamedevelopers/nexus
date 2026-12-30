#include "nova_bus.h"

#include <charconv>

namespace nexus::app::bus {

namespace {

// nova-bus's own words for why a send was refused: its first line that names nova-bus, nova-secrets or SEND FAILED,
// one printable line of at most 300 bytes; empty when it printed none. Nothing else it printed is passed on (v1
// src/server/bus_relay.cpp ownWords).
std::string own_words(const std::string& err) {
    std::size_t at = 0;
    while (at < err.size()) {
        std::size_t end = err.find('\n', at);
        if (end == std::string::npos) end = err.size();
        std::string line = err.substr(at, end - at);
        at = end + 1;
        if (line.rfind("nova-bus", 0) != 0 && line.rfind("nova-secrets", 0) != 0 && line.rfind("SEND FAILED", 0) != 0) {
            continue;
        }
        for (char& c : line) {
            if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) c = ' ';
        }
        if (line.size() > 300) line.resize(300);
        while (!line.empty() && line.back() == ' ') line.pop_back();
        return line;
    }
    return {};
}

// nova-bus older than the prefixed names refuses the server's flag (v1 src/sync/bus_peer.h novaBusTooOld).
bool nova_bus_too_old(const std::string& line) {
    return line.rfind("nova-bus ", 0) == 0 && line.find(": unknown flag --nexus-server") != std::string::npos;
}

}  // namespace

bool bus_peer_name(std::string_view name) {
    return !name.empty() && name.size() <= kMaxBusPeerBytes &&
           name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") ==
               std::string_view::npos;
}

bool outside_bus_id(std::string_view id) {
    const std::size_t dash = id.find('-');
    return !id.empty() && id.size() <= 64 && id.find_first_not_of("0123456789-") == std::string_view::npos &&
           dash != std::string_view::npos && dash == id.rfind('-') && id.front() != '-' && id.back() != '-';
}

std::string outside_bus_name(std::string_view ai, bool prefixed) {
    return (prefixed ? std::string("nexus/") : std::string()) + std::string(ai);
}

std::vector<std::string> outside_bus_as(std::string_view ai, bool prefixed) {
    std::vector<std::string> words{"--as", outside_bus_name(ai, prefixed)};
    if (prefixed) words.emplace_back("--nexus-server");
    return words;
}

std::optional<std::uint64_t> outside_bus_stream_ms(std::string_view id) {
    if (!outside_bus_id(id)) return std::nullopt;
    const auto dash = id.find('-');
    if (dash == 0 || dash == std::string_view::npos) return std::nullopt;
    std::uint64_t ms = 0;
    const auto [end, ec] = std::from_chars(id.data(), id.data() + dash, ms);
    if (ec != std::errc{} || end != id.data() + dash) return std::nullopt;
    return ms;
}

std::string outside_bus_sent_line(std::uint64_t unix_ms) {
    if (unix_ms == 0) return "Sent: at a time not known";
    const std::string t = utc_time(unix_ms);
    return t.empty() ? std::string("Sent: at a time not known") : ("Sent: " + t);
}

Status nova_bus_send(const OutboundMail& mail, bool prefixed, NovaBusSend& out) {
    out = NovaBusSend{};
    if (!bus_peer_name(mail.endpoint) || mail.endpoint.front() == '-') {
        // v1's words for a recipient that is not a name (src/sync/hub.cpp sendBus).
        return Status::Refused("bad_name",
                               "Name the recipient as an AI is named: letters, digits, '.', '_' and '-'. A name never "
                               "holds '/', but for nexus/<name>, an AI of this nexus.",
                               "name an outside AI");
    }
    if (!bus_peer_name(mail.from_ai) || mail.from_ai.front() == '-') {
        return Status::Refused("bad_name", "the sending AI's name is not a message bus name", "send as a named AI");
    }
    NovaBusSend& s = out;
    s.args = {"send"};
    const auto as_words = outside_bus_as(mail.from_ai, prefixed);
    s.args.insert(s.args.end(), as_words.begin(), as_words.end());
    s.args.insert(s.args.end(), {"--to", mail.endpoint});
    if (outside_bus_id(mail.reply_to)) s.args.insert(s.args.end(), {"--re", mail.reply_to});
    s.args.insert(s.args.end(), {"--", mail.subject, "-"});
    s.stdin_text = mail.body + "\n";
    return Status::Ok();
}

RelayVerdict sort_nova_bus_send(const OutboundMail& mail, const NovaBusSendEnd& end, std::uint64_t deadline_s) {
    RelayVerdict v;
    if (end.launched && !end.timed_out && !end.signaled && end.exit_code == 0) {
        // nova-bus send prints "<name> <id>" for each recipient; the id is kept when it is one.
        v.outcome = RelayOutcome::Relayed;
        if (end.out.rfind(mail.endpoint + " ", 0) == 0) {
            const std::size_t from = mail.endpoint.size() + 1;
            const std::size_t stop = end.out.find_first_of("\r\n", from);
            const std::string id = end.out.substr(from, stop == std::string::npos ? std::string::npos : stop - from);
            if (outside_bus_id(id)) v.words = id;
        }
        return v;
    }
    if (end.launched && (end.timed_out || end.signaled)) {
        v.outcome = RelayOutcome::Unknown;
        v.words = end.timed_out ? "it ran past " + std::to_string(deadline_s) + " s"
                                : "it was stopped by signal " + std::to_string(end.exit_code);
        return v;
    }
    v.outcome = RelayOutcome::Refused;
    if (!end.launched || end.exit_code == 126 || end.exit_code == 127) {
        v.words = "the server could not run nova-secrets and nova-bus";
    } else if (const std::string words = own_words(end.err); nova_bus_too_old(words)) {
        v.words = "nova-bus here does not take --nexus-server, which the prefixed bus names need (nova-tools after "
                  "v2.0.93 and nova-sprint after v2.0.64)";
    } else if (!words.empty()) {
        v.words = words;
    } else {
        v.words = "nova-bus send exited " + std::to_string(end.exit_code);
    }
    return v;
}

}  // namespace nexus::app::bus
