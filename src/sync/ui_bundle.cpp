#include "sync/ui_bundle.h"

#include <cstdint>

namespace nexus::sync {

std::string uiBundleStamp(std::string_view bytes) {
    if (bytes.empty()) return {};
    std::uint64_t h = 0xcbf29ce484222325ull;
    for (const char c : bytes) {
        h ^= static_cast<std::uint8_t>(c);
        h *= 0x00000100000001b3ull;
    }
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out(16, '0');
    for (int i = 15; i >= 0; --i, h >>= 4) out[static_cast<std::size_t>(i)] = kHex[h & 15];
    return out;
}

UiBundleRef makeUiBundle(std::string bytes) {
    auto b = std::make_shared<UiBundle>();
    b->stamp = uiBundleStamp(bytes);
    b->bytes = std::move(bytes);
    return b;
}

// models/UiBundle.tla Carries: sends /\ takes /\ (before \/ srv # hello). The server that calls this sends.
bool UiBundleLink::carries(const std::string& server) {
    if (takes && !server.empty() && (sent || server != hello)) sent = true;
    return sent && !server.empty();
}

void UiBundleWindow::connected(const std::string& stamp) { base_ = stamp; }

// models/UiBundle.tla Deliver: its arms in order.
UiBundleWindow::Step UiBundleWindow::got(const std::string& server, const std::string& local) {
    if (local == server) {
        base_ = server;
        return Step::InSync;
    }
    if (!refused_.empty() && refused_ == server) return Step::Refused;
    if (local != base_) return Step::Kept;
    return Step::Check;
}

void UiBundleWindow::checked(const std::string& server, bool taken) {
    if (taken) {
        base_ = server;
    } else {
        refused_ = server;
    }
}

const char* stepName(UiBundleWindow::Step step) {
    switch (step) {
        case UiBundleWindow::Step::InSync: return "in-sync";
        case UiBundleWindow::Step::Refused: return "refused";
        case UiBundleWindow::Step::Kept: return "kept";
        case UiBundleWindow::Step::Check: return "check";
    }
    return "?";
}

} // namespace nexus::sync
