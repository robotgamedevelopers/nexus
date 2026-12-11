#include "signin_forward.h"

#include <string_view>
#include <utility>
#include <vector>

#include "command.h"
#include "launch_paths.h"
#include "pr/process.h"
#if defined(NEXUS_PRAX_UPSTREAM) && NEXUS_PRAX_UPSTREAM
#include "pr/process_select.h"
#endif

namespace nexus {
namespace {

class SshForward final : public SignInForward {
public:
    explicit SshForward(std::function<void()> notify) : wake(std::move(notify)) {}
    ~SshForward() override {
        if (process) prProcessDestroy(process);
        if (launcher) prProcessLauncherDestroy(launcher);
    }

    void start(const std::string& host, std::uint16_t port, bool codexCallback, const std::string& wsl) {
        Command command;
        if (!signInForwardCommand(host, port, codexCallback, wsl, &command)) return;
        // ssh or wsl.exe by full path only (launch_paths.h): a missing one is said, never looked for on PATH.
        missing = missingProgram(command.program, isFileHere);
        if (!missing.empty()) return;
        std::vector<PrStringView> words;
        for (const auto& arg : command.arguments) words.push_back({arg.data(), arg.size()});
        PrProcessDesc desc{};
        desc.program = {command.program.data(), command.program.size()};
        desc.arguments = words.data();
        desc.argumentCount = static_cast<uint32_t>(words.size());
        desc.streams = PrProcessStreams_Pipes;
        desc.errors = PrProcessErrors_Discard;
        desc.wakeContext = this;
        desc.wake = [](void* context) {
            auto& callback = static_cast<SshForward*>(context)->wake;
            if (callback) callback();
        };
        launcher = prProcessLauncherCreate(PrProcessBackend_Default);
        if (launcher) prProcessLaunch(launcher, &desc, &process);
    }

    std::string problem() const override { return missing; }

    State poll() override {
        if (!process || prProcessState(process).exited) return State::Failed;
        if (ack != "ready\n") {
            uint8_t bytes[8]{};
            const auto count = prProcessRead(process, PrProcessStream_Output, bytes, sizeof(bytes));
            if (count > 0) ack.append(reinterpret_cast<const char*>(bytes), count);
            if (!std::string_view("ready\n").starts_with(ack)) return State::Failed;
        }
        return ack == "ready\n" ? State::Ready : State::Starting;
    }

private:
    std::function<void()> wake;
    PrProcessLauncher* launcher = nullptr;
    PrProcess* process = nullptr;
    std::string ack;
    std::string missing;
};

} // namespace

std::unique_ptr<SignInForward> forwardSignInPage(const std::string& host, std::uint16_t port, bool codexCallback,
                                                std::function<void()> wake, const std::string& wsl) {
    auto forward = std::make_unique<SshForward>(std::move(wake));
    forward->start(host, port, codexCallback, wsl);
    return forward;
}
} // namespace nexus
