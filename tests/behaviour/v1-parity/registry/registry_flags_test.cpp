#include "app/broker/registry_tool.h"
#include "core/tests/check.h"

using nexus::app::broker::GrantCheck;
using nexus::app::broker::registry_permit;

int main() {
    const GrantCheck granted = [](const std::string&, const std::string&) { return true; };
    for (bool admin : {false, true}) {
        for (const std::string op : {"list", "set"}) {
            std::vector<std::string> base{"friend", op};
            if (op == "set") base.push_back("sample");
            // The read and the granted write must otherwise be permitted.
            CHECK(registry_permit(base, admin, "stella", granted, "").empty());
            for (const std::string name : {"pg", "actor", "output"}) {
                for (const std::string prefix : {"-", "--"}) {
                    for (const std::string suffix : {"", "=", "=example"}) {
                        const auto flag = prefix + name + suffix;
                        auto args = base;
                        args.push_back(flag);
                        if (suffix.empty()) args.push_back("example");
                        const auto refusal = registry_permit(args, admin, "stella", granted, "");
                        check::report(!refusal.empty(), "server-owned flag refused", __FILE__, __LINE__,
                                      (admin ? "admin " : "grantee ") + op + " " + flag);
                    }
                }
            }
        }
    }
    return check::finish("registry_flags");
}
