#pragma once

#include "server/client_template.h"
#include "store/fs.h"

namespace nexus::server {

// The single server serializes promotions. Tests supply the filesystem and publication nonce.
bool setTemplate(store::Fs& fs, const std::string& dir, const std::string& configJSON,
                 const std::string& nonce, std::string& stamp, std::string& why);
bool getTemplate(store::Fs& fs, const std::string& dir, std::string& bytes, std::string& why);

} // namespace nexus::server
