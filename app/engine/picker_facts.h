// What the window's pickers choose from, kept by the server (PORT.md piece D2; app/sync/picker_info.h): the models each
// harness offers on each account, from the driver manager, and the sessions that can be loaded again, from the bus's
// register and the driver manager's sessions. Each is looked at only when its source has moved, and a record is written
// only when it differs from the stored one.
#pragma once

#include "app/drivers/sessions.h"
#include "app/store/store.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace nexus::app::engine {

// The name an archived session is listed under. The person's name, else the harness's, else the prompt's.
// Empty once a prompt name was decided, and a goal line is not a name.
[[nodiscard]] std::string picker_session_name(const store::Store& store, const drivers::SessionSnapshot& snap,
                                              const std::string& session_id);


class PickerFacts {
public:
    // Whether a window may be shown the session (the engine's own rule for its open ones, less that it is open).
    using Shown = std::function<bool(const std::string& session_id, const std::string& ai)>;

    PickerFacts(store::Store& store, const drivers::DriverSessionManager& drivers, Shown shown);

    [[nodiscard]] store::Status tick();

private:
    [[nodiscard]] store::Status publish_catalogs();
    [[nodiscard]] store::Status publish_archived(bool has_register);

    store::Store& store_;
    const drivers::DriverSessionManager& drivers_;
    Shown shown_;
    std::optional<std::uint64_t> catalogs_seen_;   // the manager's catalogs_version as last written
    store::Bytes register_bytes_;                  // reused, so that a tick allocates nothing for it
    std::optional<std::uint64_t> register_seen_;   // the bus register's record version as last written
};

}  // namespace nexus::app::engine
