// The server's terminals and a window's end of them in the engines (roadmap row 4.19; app/terminals): one centre for
// the life of the server engine, whatever links come and go, and one link beside each sync channel.
#include "app/engine/engine.h"

#include "app/terminals/terminal_runner.h"

#include "core/platform/platform.h"

#include <chrono>
#include <cstdint>
#include <memory>

namespace nexus::app::engine {

std::unique_ptr<terminals::TerminalServerLink> UnifiedServerEngine::open_terminals(sync::ChannelTransport& transport) {
    if (!terminals_) {
        terminals_ = std::make_unique<terminals::TerminalCentre>(
            terminals::new_epoch(), [this]() -> std::unique_ptr<terminals::TerminalHost> {
                if (cfg_.terminal_host_override) return cfg_.terminal_host_override();
                terminals::ScreenFactory screens = cfg_.terminal_screens;
                if (!screens) {
                    screens = [](std::uint32_t, std::uint32_t, std::string& why) {
                        why = "no-emulator";
                        return std::unique_ptr<terminals::TerminalScreen>();
                    };
                }
                return std::make_unique<terminals::TerminalRunner>(
                    [] { return terminals::login_shell(core::platform::environment_entries()); }, std::move(screens));
            },
            [] {
                return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count());
            });
    }
    // Who the link belongs to is known from how it was made: the local pair core gives this engine is the owner's, and so
    // is a window's from another machine, which came by ssh to the owner's own login (window_door.h).
    return std::make_unique<terminals::TerminalServerLink>(*terminals_, transport, cfg_.local_roster_window);
}

void UnifiedServerEngine::tick_terminals() {
    if (terminal_link_) terminal_link_->tick();
    for (auto& [name, window] : windows_) window.terminals->tick();
}

int UnifiedServerEngine::terminals_ready_fd() const { return terminals_ ? terminals_->ready_fd() : -1; }

}  // namespace nexus::app::engine
