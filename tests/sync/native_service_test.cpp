// A message the server policy routes to a native service (policy/rules/server/conversation.star, config.json
// "services") whose handler fails: the session is told the service failed and why, in the handler's own words, and
// nothing is sent. Logic only, and one file in the test's own working directory: the server bundle this build
// packages, with one service configured. No clock, no network.

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

#include "policy/stale.h"
#include "sync/hub.h"

namespace {

using namespace nexus::sync;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

// The packaged server bundle with ada's messages routed to the native service `service`, written to `path`.
bool writeBundle(const std::string& path, const std::string& service) {
    std::string why;
    std::string bundle = nexus::policy::packagedBundle("server", why);
    const std::string key = "\"config\":{";
    const auto at = bundle.find(key);
    if (bundle.empty() || at == std::string::npos) {
        std::fprintf(stderr, "no packaged server bundle with a config: %s\n", why.c_str());
        return false;
    }
    bundle.insert(at + key.size(), "\"services\":{\"ada\":{\"native\":\"" + service + "\"}},");
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << bundle;
    return static_cast<bool>(out);
}

}  // namespace

int main() {
    const std::string path = std::filesystem::absolute("native-service-bundle.json").string();
    if (!writeBundle(path, "text.digest")) {
        return 1;
    }
    MemoryStore store;
    Hub hub(store, {}, nullptr, [&] { return path; });
    hub.registerService("text.digest", [](const std::string&) -> std::string {
        throw std::runtime_error("the digest table is not loaded");
    });
    Action ensure;
    ensure.num = 1;
    ensure.kind = ActionKind::Ensure;
    ensure.aiName = "ada";
    CHECK(hub.apply(ensure));
    const SessionView* ada = hub.state().first("ada");
    CHECK(ada != nullptr);
    if (ada == nullptr) {
        return 1;
    }
    const SessionId id = ada->id;
    Action send;
    send.num = 2;
    send.kind = ActionKind::Send;
    send.session = id;
    send.text = "abc";
    std::string why;
    CHECK(!hub.apply(send, &why));
    const auto* after = hub.state().find(id);
    const std::string told = after != nullptr && !after->entries.empty() ? after->entries.back()->text : std::string();
    CHECK(told == "Native service text.digest failed to handle the request: the digest table is not loaded");
    if (failures != 0) {
        std::fprintf(stderr, "told: %s\n%d check(s) failed\n", told.c_str(), failures);
        return 1;
    }
    std::printf("native service: a failure tells the session the service and its cause\n");
    return 0;
}
