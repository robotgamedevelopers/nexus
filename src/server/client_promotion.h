// A promotion runs on the link of the window that asked. Only the server publishes a template. Only the
// source window records the resulting stamp now. Other windows get it through their normal next connection.
#pragma once

#include <functional>
#include <string>

namespace nexus::server {

class ClientPromotion {
public:
    using Publish = std::function<bool(const std::string& config, std::string& stamp, std::string& why)>;

    // Either send a request on the same link or complete the caller with a receipt or error.
    struct Step {
        std::string request;
        std::string receipt;
        std::string error;
    };

    Step start(const std::string& who, const std::string& key, const std::string& value);
    // A reply already matched to this outstanding request on its original link.
    Step reply(const std::string& answer, const Publish& publish);
    Step lost();

private:
    enum class Phase { Idle, Export, Remember, Done };
    Phase phase_ = Phase::Idle;
};

} // namespace nexus::server
