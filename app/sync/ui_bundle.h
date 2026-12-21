#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace nexus::app::sync {

// v1 policy verdicts use a 64-bit FNV-1a stamp. Empty bytes mean no bundle.
inline std::string ui_bundle_stamp(std::string_view bytes) {
    if (bytes.empty()) return {};
    std::uint64_t h = 0xcbf29ce484222325ull;
    for (const char c : bytes) {
        h ^= static_cast<std::uint8_t>(c);
        h *= 0x00000100000001b3ull;
    }
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out(16, '0');
    for (std::size_t i = out.size(); i > 0; --i, h >>= 4) out[i - 1] = kHex[h & 15];
    return out;
}

struct UiBundle {
    std::string stamp;
    std::string bytes;
};
using UiBundleRef = std::shared_ptr<const UiBundle>;

inline UiBundleRef make_ui_bundle(std::string bytes) {
    auto bundle = std::make_shared<UiBundle>();
    bundle->stamp = ui_bundle_stamp(bytes);
    bundle->bytes = std::move(bytes);
    return bundle;
}

// Both a background policy timer and the first visible frame may call tick.
// Serialize these calls on the policy thread. The loader must swap the live
// program only on success, leaving the last good program in place on failure.
class UiBundlePolicy {
public:
    struct Verdict {
        std::string stamp;
        bool applied;
    };

    void load(UiBundleRef bundle) { pending_ = std::move(bundle); }

    template<class Loader>
    bool tick(Loader&& loader) {
        if (!pending_) return false;
        auto next = std::move(pending_);
        verdict_ = Verdict{next->stamp, loader(next->bytes)};
        return true;
    }

    const std::optional<Verdict>& verdict() const { return verdict_; }

private:
    UiBundleRef pending_;
    std::optional<Verdict> verdict_;
};

inline std::string ui_bundle_taken(const std::string& stamp) {
    return "nexus: client policy: took the server's UI bundle " + stamp;
}

inline std::string ui_bundle_refused(const std::string& stamp, const std::string& reason) {
    return "nexus: client policy: the server's UI bundle " + stamp +
        " was not taken: " + reason + ". This window keeps its own rules.";
}

inline std::string ui_bundle_kept(const std::string& stamp, const std::string& file) {
    return "nexus: client policy: " + file +
        " changed on this machine since this window linked, so it stays over the server's UI bundle " +
        stamp + " until the window links again";
}

struct UiBundleLink {
    bool takes = false;
    std::string hello;
    bool sent = false;

    // After the first change, also carry deployments that restore the Hello stamp.
    bool carries(const std::string& server) {
        if (takes && !server.empty() && server != hello) sent = true;
        return sent && !server.empty();
    }
};

class UiBundleWindow {
public:
    enum class Step { InSync, Refused, Kept, Check };

    // Reconnecting establishes a new local baseline while preserving a refusal.
    void connected(const std::string& stamp) { base_ = stamp; }

    Step got(const std::string& server, const std::string& local) {
        if (local == server) {
            base_ = server;
            return Step::InSync;
        }
        if (!refused_.empty() && refused_ == server) return Step::Refused;
        if (local != base_) return Step::Kept;
        return Step::Check;
    }

    // Report success only after validation and the local write both succeed.
    void checked(const std::string& server, bool taken) {
        if (taken) base_ = server;
        else refused_ = server;
    }

    const std::string& base() const { return base_; }
    const std::string& refused() const { return refused_; }

private:
    std::string base_;
    std::string refused_;
};

inline const char* step_name(UiBundleWindow::Step step) {
    switch (step) {
        case UiBundleWindow::Step::InSync: return "in-sync";
        case UiBundleWindow::Step::Refused: return "refused";
        case UiBundleWindow::Step::Kept: return "kept";
        case UiBundleWindow::Step::Check: return "check";
    }
    return "?";
}

} // namespace nexus::app::sync
