#pragma once

#include "app/store/codec.h"
#include "app/window/window_shell.h"
#include "core/platform/platform.h"

namespace nexus::app::engine {

// One selection per local desktop installation. AI names survive primary
// promotion, and session IDs are checked against the first complete roster.
class RosterSelection {
public:
    explicit RosterSelection(std::string path) : path_(std::move(path)) {}

    [[nodiscard]] core::platform::Status load() {
        namespace cp = core::platform;
        std::string bytes;
        const auto status = cp::read_file(path_, 4 + 4 + 512 + 8, bytes);
        if (status.code == cp::Code::not_found) return {};
        if (!status.ok()) return status;

        store::Reader reader(store::ByteSpan(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()));
        const auto version = reader.u32();
        auto ai = reader.str();
        const auto session = reader.u64();
        if (!reader.ok() || !reader.done() || version != 1 || ai.empty() != (session == 0)) {
            return {cp::Code::invalid, 0, "invalid desktop selection checkpoint"};
        }
        ai_ = std::move(ai);
        session_ = session;
        return {};
    }

    // The session the last window had selected, 0 for none: the one this window's first tab will be.
    std::uint64_t session() const noexcept { return session_; }

    void restore(window::WindowShell& shell) const {
        if (ai_.empty()) return;
        const auto id = shell.tab_strip().roster_tab_id(ai_);
        if (id == 0 || !shell.tab_strip().find_tab(id)) return;

        // The AI can still exist after its saved session has been archived.
        // Keep the selection that reconciliation chose in that case.
        (void)shell.select_tab(id, 0.0);
        (void)shell.select_session(id, session_, 0.0);
    }

    // What restore selects. Empty ai and session 0 is the Dashboard, which has no conversation.
    [[nodiscard]] const std::string& shown_ai() const { return ai_; }
    [[nodiscard]] std::uint64_t shown_session() const { return session_; }

    [[nodiscard]] core::platform::Status save(const window::WindowShell& shell) {
        const auto* tab = shell.tab_strip().active_tab();
        const bool roster_tab = tab && tab->group == window::TabGroup::Ai &&
                                !tab->ai_opened_secondary && tab->session_id != 0 &&
                                shell.tab_sessions(tab->tab_id);
        const std::string_view ai = roster_tab ? std::string_view(tab->title) : std::string_view{};
        const auto session = roster_tab ? tab->session_id : 0;
        if (ai == ai_ && session == session_) return {};

        store::Writer writer;
        writer.u32(1);
        writer.str(ai);
        writer.u64(session);
        const auto& bytes = writer.out();
        core::platform::Lock lock;
        if (auto status = core::platform::Lock::try_acquire(path_ + ".lock", lock); !status.ok()) return status;
        auto status = core::platform::durable_replace(path_, bytes.data(), bytes.size());
        if (status.ok()) {
            ai_ = ai;
            session_ = session;
        }
        return status;
    }

private:
    std::string path_;
    std::string ai_;
    std::uint64_t session_ = 0;
};

}  // namespace nexus::app::engine
