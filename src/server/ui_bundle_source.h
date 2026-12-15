// The server's client UI bundle (sync/ui_bundle.h, docs/ui-configuration.md "The UI comes from the server"): the
// bundle applied on the server's machine, ~/.nexus/client/policy.bundle.json beside the server's own home, which a
// deploy and `nexus-policy apply client` there write. The server reads it at its start and again whenever the file
// changes, and every linked window that takes it is sent it (server/server.cpp stateOf, models/UiBundle.tla Deploy).
//
// With no applied bundle the server sends none, and each window runs its own rules, as before. It never sends the
// rules its build packages in place of one: the window on the server's own machine shares that file, and would write
// them there as an applied bundle, which a later build would then run in place of its own packaged rules.

#pragma once

#include <cstdint>
#include <string>

#include "sync/ui_bundle.h"

namespace nexus::server {

class UiBundleSource {
public:
    // `path`: the applied bundle's file (empty: none, on a server with no home).
    explicit UiBundleSource(std::string path);

    // Reads the bundle again when its file changed (size, time or presence) since the last read, or on the first
    // call. True when the bundle's stamp changed (a file removed: none from now). `why`, when given, is set when the
    // file is there but cannot be taken (unreadable, or past a bundle's limit); the bundle in use stays.
    bool refresh(std::string* why = nullptr);
    // The bundle now; null when there is no applied bundle.
    const sync::UiBundleRef& bundle() const { return bundle_; }
    std::string stamp() const { return bundle_ ? bundle_->stamp : std::string(); }

private:
    std::string path_;
    sync::UiBundleRef bundle_;
    bool read_ = false;
    bool present_ = false;
    std::uintmax_t size_ = 0;
    std::int64_t time_ = 0;
};

} // namespace nexus::server
