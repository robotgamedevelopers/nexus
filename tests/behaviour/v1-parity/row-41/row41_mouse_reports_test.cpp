// v1 parity, PORTS row 41 (v1 1.0.72, #1909): a server terminal tab sends mouse reports to the program when it asks.
// They use SGR encoding with server-grid coordinates, drop orphan releases, keep Shift for local selection, and
// release on hide or cancel. The cases are in tests/fixtures/v1-parity/row-41/cases.tsv, and their README cites v1.
//
// Expected today (v2 at 2542e007f): FAILS. v2 has no server terminal tab, so make_row41_terminal() is the weak default
// and returns nullptr. Once the port defines it, every fixture step must match exactly: whether the event was taken,
// and the one TerminalInput's bytes, or no action at all.
//
// No clock, socket, network or process. The fixture path comes from argv[1] or NEXUS_ROW41_FIXTURE.

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "row41_seam.h"

namespace nexus::v1parity {
__attribute__((weak)) std::unique_ptr<Row41Terminal> make_row41_terminal() { return nullptr; }
}  // namespace nexus::v1parity

namespace {

using namespace nexus::v1parity;

constexpr std::uint64_t kTerminal = (std::uint64_t{7} << 32) | 1;

std::vector<std::string> split(const std::string& line) {
    std::vector<std::string> f;
    std::string cur;
    for (char c : line) {
        if (c == '\t') { f.push_back(cur); cur.clear(); } else cur += c;
    }
    f.push_back(cur);
    return f;
}

std::string unescape(const std::string& s) {
    if (s == "-") return {};
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size() && s[i + 1] == 'e') { out += '\x1b'; ++i; } else out += s[i];
    }
    return out;
}

std::string visible(const std::string& s) {
    std::string out;
    for (char c : s) out += c == '\x1b' ? std::string("\\e") : std::string(1, c);
    return out.empty() ? "-" : out;
}

struct At { Where where = Where::None; int column = 0, row = 0; };

At at(const std::string& s) {
    if (s == "gutter") return {Where::Gutter, 1, 1};
    if (s == "below") return {Where::Below, 1, 0};
    if (s == "beyond") return {Where::Beyond, 0, 0};
    if (s == "-" || s.empty()) return {};
    const auto comma = s.find(',');
    return {Where::Cell, std::atoi(s.substr(0, comma).c_str()), std::atoi(s.substr(comma + 1).c_str())};
}

}  // namespace

#include "../common/parity_line.h"
int main(int argc, char** argv) {
    const char* path = argc > 1 ? argv[1] : std::getenv("NEXUS_ROW41_FIXTURE");
    if (path == nullptr) {
        std::fprintf(stderr, "row-41: give the fixture path (argv[1] or NEXUS_ROW41_FIXTURE)\n");
        return 2;
    }
    std::ifstream in(path);
    if (!in) {
        std::fprintf(stderr, "row-41: cannot read %s\n", path);
        return 2;
    }
    auto tab = make_row41_terminal();
    if (!tab) {
        std::fprintf(stderr, "row-41 FAIL: v2 lacks server terminal mouse reports (no terminal tab behind "
                             "make_row41_terminal; v1 #1909 not ported)\n");
        parity_line("v1parity_row41_mouse_reports", 0, 1);
        return 1;
    }
    int failures = 0, steps = 0;
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        const auto f = split(line);
        if (f.size() != 10) { std::fprintf(stderr, "row-41: bad fixture line: %s\n", line.c_str()); return 2; }
        ++steps;
        const std::string& step = f[0];
        const std::string& op = f[1];
        const std::uint32_t pointer = f[3] == "-" ? 0 : static_cast<std::uint32_t>(std::atoi(f[3].c_str()));
        const auto button = static_cast<std::uint8_t>(f[4] == "-" ? 0 : std::atoi(f[4].c_str()));
        const At where = at(f[5]);
        const bool shift = f[6] == "1";
        bool taken = false;
        bool input = true;
        tab->takeSent();
        if (op == "serve") { tab->serve(f[2] == "-" ? std::string() : f[2]); input = false; }
        else if (op == "hide") { tab->hide(); input = false; }
        else if (op == "disconnect") { tab->disconnect(); input = false; }
        else if (op == "reconnect") { tab->reconnect(); input = false; }
        else if (op == "press") taken = tab->press(pointer, button, where.where, where.column, where.row, shift);
        else if (op == "move") taken = tab->move(pointer, where.where, where.column, where.row);
        else if (op == "release") taken = tab->release(pointer, button, where.where, where.column, where.row);
        else if (op == "cancel") taken = tab->cancel(pointer);
        else if (op == "wheel_up") taken = tab->wheelUp(where.where, where.column, where.row);
        else { std::fprintf(stderr, "row-41: unknown op %s\n", op.c_str()); return 2; }
        // serve/reconnect may resize; only TerminalInput is the row's concern.
        std::vector<SentAction> inputs;
        for (auto& a : tab->takeSent()) if (a.kind == "TerminalInput") inputs.push_back(std::move(a));
        const std::string want = unescape(f[8]);
        bool ok = true;
        if (input && f[7] != "-" && taken != (f[7] == "1")) ok = false;
        if (want.empty()) ok = ok && inputs.empty();
        else ok = ok && inputs.size() == 1 && inputs[0].terminal == kTerminal && inputs[0].bytes == want;
        if (!ok) {
            ++failures;
            std::string got;
            for (const auto& a : inputs) got += (got.empty() ? "" : " | ") + visible(a.bytes);
            std::fprintf(stderr, "row-41 step %s %s (%s): want taken=%s bytes=%s; got taken=%d bytes=%s\n",
                         step.c_str(), op.c_str(), f[9].c_str(), f[7].c_str(), f[8].c_str(), taken ? 1 : 0,
                         got.empty() ? "-" : got.c_str());
        }
    }
    std::printf("row-41: %d steps, %d failed\n", steps, failures);
    parity_line("v1parity_row41_mouse_reports", steps - failures, failures);
    return failures == 0 ? 0 : 1;
}
