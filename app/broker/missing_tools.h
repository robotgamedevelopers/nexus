// nexus_asked, nexus_rough_edge, nexus_source, nexus_ask_secret and project_shell.
#pragma once

#include "app/broker/mcp_server.h"

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace nexus::app::broker {

class PortedTools {
public:
    explicit PortedTools(const BrokerConfig& cfg);
    ~PortedTools();

    void append(std::vector<ToolSpec>& tools) const;
    // True when `tool` is one of these five (nexus_source only once a source folder is bound).
    bool handle(const CallerContext& caller, const std::string& tool, const JsonValue& args, ProcessRunner* runner,
                VaultPromptHost* prompt, VaultSecretStore* store, SecretRedactor* redactor, BrokerInfraResult& out);

    void fail_next_write(std::string problem);
    std::vector<McpServer::HouseTell> pass(std::uint64_t now, const std::vector<std::string>& ais);
    bool delivered(const std::string& to, const std::string& edge, std::uint64_t now);
    void restart(std::string version, std::string build, std::map<std::string, std::string> fixed);

    const std::string& source_dir() const { return source_dir_; }

private:
    struct House;
    std::unique_ptr<House> house_;
    std::string source_dir_;
    std::string source_build_;
    std::string source_version_;
    std::string project_root_;
    std::string project_home_;
    std::string work_base_;
    ClockMsFn clock_;

    std::uint64_t now() const { return clock_ ? clock_() : 0; }
    BrokerInfraResult house_call(const CallerContext& caller, const std::string& tool, const JsonValue& args);
    BrokerInfraResult source_call(const JsonValue& args) const;
    BrokerInfraResult ask_secret(const CallerContext& caller, const JsonValue& args, VaultPromptHost* prompt,
                                 VaultSecretStore* store, SecretRedactor* redactor) const;
    BrokerInfraResult project_shell(const CallerContext& caller, const JsonValue& args, ProcessRunner* runner) const;
};

}  // namespace nexus::app::broker
