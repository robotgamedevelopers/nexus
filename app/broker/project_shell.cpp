// project_shell is listed and refused. Part one does not run a process.
#include "app/broker/missing_tools.h"

namespace nexus::app::broker {

BrokerInfraResult PortedTools::project_shell(const CallerContext&, const JsonValue&, ProcessRunner*) const {
    BrokerInfraResult r;
    r.ok = false;
    r.refused = true;
    r.text = "refused: project_shell is not available on this server.";
    r.action = "run";
    return r;
}

}  // namespace nexus::app::broker
