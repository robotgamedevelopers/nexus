#pragma once

#include "server/bus_attachment.h"
#include "server/bus_grants.h"
#include "server/bus_listener.h"
#include "server/bus_sprint.h"
#include "sync/hub.h"

namespace nexus::server {

// Receives only on this machine's assigned inboxes. The window sees the durable transcript entry.
class BusInbox {
public:
    BusInbox(const std::string& home, const std::string& self, std::string machine, std::string host, int serverDirFd);
    ~BusInbox();
    // sprintBus: the sprint's Redis with prefixed names, "" with bare (BusGrants::refresh).
    void refresh(const std::string& driversFile, const accounts::Registry* registry, std::int64_t now,
                 const std::string& sprintBus = {});
    BusAccept receive(sync::Hub& hub, const std::string& recipient, const BusMessage& message);
    // How the sprint's mail is taken (server/bus_sprint.h): nexus-sprint's path and the services.json it runs
    // nova-sprint as. Unset, a deal is shown as it came, saying it was not taken.
    void sprintWith(std::string helper, std::string services, SprintDesk::Runner run, SprintDesk::Spawn spawn = {});
    const SprintDesk& sprint() const { return sprint_; }
    const std::map<std::string, std::set<std::string>>& knownSenders() const { return grants_.knownSenders(); }
    // Each inbox this server hooks, with its Redis address: where its AI sends from (server/bus_relay.h).
    const std::map<std::string, std::string>& inboxes() const { return inboxes_; }
    const std::map<std::string, std::string>& lookupProblems() const { return grants_.lookupProblems(); }
    BusListeners listeners;

private:
    struct Prepared {
        BusBody body;
        std::string problem;
    };
    struct Writing {
        std::string workspace, address, id;
        bool filtered;
        std::future<Prepared> result;
    };
    int serverDirFd_;
    BusGrants grants_;
    std::string home_, machine_, host_, grantError_;
    std::map<std::string, std::string> workspaces_, errors_, inboxes_;
    std::map<std::string, Writing> writing_;
    SprintDesk sprint_;
    BusAccept refuse(const std::string& recipient, const std::string& why);
};

} // namespace nexus::server
