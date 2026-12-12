#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace nexus::nova {

struct Registry {
    std::string dsn = "postgres://nova_config@127.0.0.1:5432/nova?sslmode=disable";
    std::string passwordSecret = "NOVA_PG_CONFIG_PASSWORD";

    std::string passwordScript() const;
};

bool isGrantIdentifier(std::string_view s);
bool granted(const std::string& dir, const std::string& principal, const std::string& capability);
bool readOwned(const std::string& path, std::size_t limit, std::string& out, std::string& errOut, bool& notExist);
bool readRegistry(const std::string& serverDir, Registry& out, std::string& errOut);

std::string wayOut(std::string_view how, std::string_view what);
std::string refusal(const std::string& dir, const std::string& principal, const std::string& capability);

bool hintCall(std::string_view family, std::string_view rest, std::string& out);
std::string nexusHints(std::string_view text);

}  // namespace nexus::nova
