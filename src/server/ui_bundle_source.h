// The server's client UI bundle (sync/ui_bundle.h, docs/ui-configuration.md "The UI comes from the server"): the
// bundle applied on the server's machine, ~/.nexus/client/policy.bundle.json beside the server's own home (which a
// deploy and `nexus-policy apply client` there write), else the client rules this build packages. The server reads it
// at its start and again whenever the file changes, and every linked window that takes it is sent it
// (server/server.cpp stateOf, models/UiBundle.tla Deploy).

#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "sync/ui_bundle.h"

namespace nexus::server {

class UiBundleSource {
public:
    // `path`: the applied bundle's file. `packaged`: the bundle this build packages for the window
    // (policy::packagedBundle("client")), or empty and why.
    using Packaged = std::function<std::string(std::string& why)>;
    UiBundleSource(std::string path, Packaged packaged);

    // Reads the bundle again when its file changed (size, time or presence) since the last read, or on the first
    // call. True when the bundle's stamp changed; `why`, when given, is set to a reason the bundle could not be read
    // (the one in use stays, and a file that cannot be read leaves the packaged rules only when there was none).
    bool refresh(std::string* why = nullptr);
    // The bundle now; null only when there is neither a file nor packaged rules.
    const sync::UiBundleRef& bundle() const { return bundle_; }
    std::string stamp() const { return bundle_ ? bundle_->stamp : std::string(); }

private:
    std::string path_;
    Packaged packaged_;
    sync::UiBundleRef bundle_;
    bool read_ = false;
    bool present_ = false;
    std::uintmax_t size_ = 0;
    std::int64_t time_ = 0;
};

} // namespace nexus::server
