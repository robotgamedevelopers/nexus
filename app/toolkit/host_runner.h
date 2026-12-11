// Standalone nexus-tools host runner built on core::platform (not linked into the in-process broker).
#pragma once

#include "app/toolkit/toolkit.h"

namespace nexus::app::toolkit {

class StandaloneHostRunner final : public HostRunner {
public:
    bool executable_path(std::string& out, std::string& error) const override;
    bool make_temp_dir(std::string_view prefix, std::string& out, std::string& error) const override;
    void remove_dir(const std::string& path) const override;
    HostOutput run(const HostCommand& cmd) const override;
};

}  // namespace nexus::app::toolkit
