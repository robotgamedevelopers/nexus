#include "ui_layer.h"

#include <memory>

#include "policy/host.h"
#include "window_app.h"

extern "C" {
using NexusUiCheck = const char* (*)(void*, const char*);
char* nexus_ui_v1(const char* dir, const char* request, NexusUiCheck check, void* context);
void nexus_star_free_v1(char*);
}

namespace nexus {
namespace {
struct Check {
    std::string bundle;
    std::string why;   // the last answer, kept alive until the next check
};

// The window's verdict on the candidate layer: a fresh client host with the bundle and the layer, then the window's
// own validator over its answers. Null when the window takes it.
const char* check(void* context, const char* candidate) {
    auto& state = *static_cast<Check*>(context);
    policy::Host host("client");
    state.why.clear();
    if (host.adoptLayer(state.bundle, candidate, state.why) == 0)
        return state.why.empty() ? (state.why = "the policy did not compile").c_str() : state.why.c_str();
    state.why = windowPolicyProblem(host);
    return state.why.empty() ? nullptr : state.why.c_str();
}
} // namespace

std::string uiLayerCall(const std::string& dir, const std::string& request) {
    Check state{dir + "/policy.bundle.json", {}};
    std::unique_ptr<char, decltype(&nexus_star_free_v1)> answer(
        nexus_ui_v1(dir.c_str(), request.c_str(), check, &state), nexus_star_free_v1);
    return answer ? std::string(answer.get()) : std::string(R"({"ok":false,"why":"no answer"})");
}

} // namespace nexus
