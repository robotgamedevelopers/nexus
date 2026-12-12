#include "sync/formats.h"

#include <algorithm>
#include <vector>

#include "wire/tables.h"

namespace nexus::sync {

#ifndef NEXUS_VERSION
#define NEXUS_VERSION ""
#endif

const Hello kHello{kStateFormat, kMinPeer, kSchemaBuild, NEXUS_VERSION,
                   std::string(kCapMerge) + " " + kCapBlankSlate + " " + kCapStopBlank + " " + kCapDurableAck};

bool hasCapability(std::string_view capabilities, std::string_view word) {
    while (!capabilities.empty()) {
        const auto space = capabilities.find(' ');
        if (capabilities.substr(0, space) == word) return true;
        if (space == std::string_view::npos) break;
        capabilities.remove_prefix(space + 1);
    }
    return false;
}
const Hello kWindowHello{kStateFormat, kOldestServer, kSchemaBuild, NEXUS_VERSION};

// The link's format and the schema cannot drift apart: an edit of schema/Nexus.schema moves the generated build
// version, and this build stops here until formats.h says what the edit is (its kStateFormat comment).
static_assert(kSchemaBuild == nexuswire::BuildVersion,
    "schema/Nexus.schema changed: schema's build version is no longer sync::kSchemaBuild. Decide whether an older "
    "peer must refuse the change (a kind or field the other end must act on: raise kStateFormat and that end's floor, "
    "and add the row to docs/formats.md) or reads through it (the number stays), then set kSchemaBuild in "
    "src/sync/formats.h to nexuswire::BuildVersion (schema/gen/NexusTable.h)");

std::string windowRefusal(std::uint32_t window, std::uint32_t oldest) {
    if (window >= oldest) {
        return std::string();
    }
    return "This window is too old for nexus-server (it reads state format " + std::to_string(window) +
        ", and the server sends " + std::to_string(oldest) + " or later): update nexus.";
}

std::string serverRefusal(std::uint32_t server, std::uint32_t oldest) {
    if (server >= oldest) {
        return std::string();
    }
    return "nexus-server is too old for this window (it sends state format " + std::to_string(server) +
        ", and the window reads " + std::to_string(oldest) + " or later): update nexus-server, then run "
        "`nexus-server stop` so the next window starts the new one.";
}

std::string refusalOfWindow(const Hello& window, const Hello& server) {
    const std::string refused = windowRefusal(window.proto, server.minPeer);
    if (!refused.empty()) {
        return refused;
    }
    return serverRefusal(server.proto, window.minPeer);
}

std::string refusalOfServer(const Hello& server, const Hello& window) {
    const std::string refused = serverRefusal(server.proto, window.minPeer);
    if (!refused.empty()) {
        return refused;
    }
    return windowRefusal(window.proto, server.minPeer);
}

std::string refusalIn(const std::string& line) {
    static const char* const kOpeners[] = {
        "This window is too old for nexus-server",
        "nexus-server is too old for this window",
    };
    std::size_t first = std::string::npos;
    for (const char* opener : kOpeners) {
        first = std::min(first, line.find(opener));
    }
    return first == std::string::npos ? std::string() : line.substr(first);
}

UpdateSide sideToUpdate(const Hello& window, const Hello& server) {
    if (window.proto < server.minPeer) {
        return UpdateSide::Window;
    }
    if (server.proto < window.minPeer) {
        return UpdateSide::Server;
    }
    return UpdateSide::None;
}

namespace {

std::string hex64(std::uint64_t v) {
    static const char digits[] = "0123456789abcdef";
    std::string out = "0x";
    for (int shift = 60; shift >= 0; shift -= 4) {
        out += digits[(v >> shift) & 15];
    }
    return out;
}

} // namespace

std::string schemaDifference(const Hello& window, const Hello& server) {
    if (window.schema == 0 || server.schema == 0 || window.schema == server.schema ||
            sideToUpdate(window, server) != UpdateSide::None) {
        return std::string();
    }
    return "the window speaks schema build " + hex64(window.schema) + " and nexus-server " + hex64(server.schema) +
        " (wire format " + std::to_string(linkFormat(window.proto, server.proto)) +
        " on the link): compatible; a field or kind either does not know is skipped and counted";
}

namespace {

const char kHex[] = "0123456789abcdef";

int hexValue(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    return -1;
}

// The longest Hello text read: a Hello is two numbers and its id table, well under a hundred bytes; a later version's
// may add a few fields.
constexpr std::size_t kHelloTextMax = 1024;

} // namespace

std::string helloText(const Hello& hello) {
    nexuswire::HelloBuilder b;
    b.GetRoot()->proto = hello.proto;
    b.GetRoot()->min_peer = hello.minPeer;
    b.GetRoot()->schema = hello.schema;
    if (!hello.version.empty()) {
        nexuswire::TableStringEmplace(b.main, b.GetRoot()->version, hello.version.data(),
            static_cast<int64_t>(hello.version.size()));
    }
    if (!hello.capabilities.empty()) {
        nexuswire::TableStringEmplace(b.main, b.GetRoot()->capabilities, hello.capabilities.data(),
            static_cast<int64_t>(hello.capabilities.size()));
    }
    if (!hello.uiBundle.empty()) {
        nexuswire::TableStringEmplace(b.main, b.GetRoot()->ui_bundle, hello.uiBundle.data(),
            static_cast<int64_t>(hello.uiBundle.size()));
    }
    if (!b.Lock()) {
        return std::string();
    }
    const int64_t need = nexuswire::HelloMeasure(b);
    if (need <= 0) {
        return std::string();
    }
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(need));
    const int64_t wrote = nexuswire::HelloSave(b, bytes.data(), need);
    if (wrote != need) {
        return std::string();
    }
    std::string text;
    text.reserve(bytes.size() * 2);
    for (std::uint8_t v : bytes) {
        text += kHex[v >> 4];
        text += kHex[v & 15];
    }
    return text;
}

bool readHello(const std::string& text, Hello* out, std::string* why, int* unknown) {
    if (text.empty() || text.size() % 2 != 0 || text.size() > kHelloTextMax) {
        *why = "a Hello of " + std::to_string(text.size()) + " characters, not an even number from 2 to " +
            std::to_string(kHelloTextMax);
        return false;
    }
    std::vector<std::uint8_t> bytes(text.size() / 2);
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        const int hi = hexValue(text[2 * i]);
        const int lo = hexValue(text[2 * i + 1]);
        if (hi < 0 || lo < 0) {
            *why = "a Hello that is not lowercase hex";
            return false;
        }
        bytes[i] = static_cast<std::uint8_t>(hi * 16 + lo);
    }
    const int64_t size = static_cast<int64_t>(bytes.size());
    const int64_t need = nexuswire::HelloLoadMeasure(bytes.data(), size);
    if (need < 0) {
        *why = "a Hello that does not load as schema's table";
        return false;
    }
    std::vector<std::uint8_t> region(static_cast<std::size_t>(need));
    nexuswire::TableReport report;
    const nexuswire::Hello* h = nexuswire::HelloLoad(region.data(), need, bytes.data(), size, &report);
    if (h == nullptr || report.damaged || report.refused) {
        *why = "a Hello that does not load as schema's table";
        return false;
    }
    if (h->proto == 0) {
        *why = "a Hello with proto 0";
        return false;
    }
    if (unknown != nullptr) {
        *unknown = report.unknown;
    }
    const nexuswire::TableStringView ver = nexuswire::TableStringAt(h->version);
    const nexuswire::TableStringView caps = nexuswire::TableStringAt(h->capabilities);
    const nexuswire::TableStringView bundle = nexuswire::TableStringAt(h->ui_bundle);
    const auto str = [](const nexuswire::TableStringView& v) {
        return v.data == nullptr ? std::string() : std::string(v.data, static_cast<std::size_t>(v.length));
    };
    *out = Hello{h->proto, h->min_peer, h->schema, str(ver), str(caps), str(bundle)};
    return true;
}

} // namespace nexus::sync
