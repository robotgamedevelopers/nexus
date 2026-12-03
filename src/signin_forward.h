// A remote enrollment page has a fixed loopback origin for its cookie and POST checks.
// The desktop keeps that origin by owning the same port locally for the lifetime of the flow.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace nexus {

class SignInForward {
public:
    enum class State { Starting, Ready, Failed };
    virtual ~SignInForward() = default;
    virtual State poll() = 0;
    // Why a Failed forward could not start, when it knows (a missing ssh or wsl.exe, launch_paths.h); else empty.
    virtual std::string problem() const { return {}; }
};

// The forward of `port` on `host`'s loopback to this machine's (command.h signInForwardCommand): ssh here, or with
// `wsl` (Windows) ssh inside WSL2 through it. Its poll is Failed at once for a command it refuses.
std::unique_ptr<SignInForward> forwardSignInPage(const std::string& host, std::uint16_t port, bool codexCallback,
                                                std::function<void()> wake, const std::string& wsl = std::string());

} // namespace nexus
