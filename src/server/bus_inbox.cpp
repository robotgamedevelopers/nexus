#include "server/bus_inbox.h"
#include "server/home.h"
#include "sync/bus_envelope.h"
#include "sync/bus_peer.h"

#include <chrono>
#include <cstdio>
#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <fstream>
#include <unistd.h>
#include <sstream>

namespace nexus::server {

using namespace std::chrono_literals;
namespace {
void reportBus(const std::string& reason) {
    std::fprintf(stderr, "nexus-server: message bus: %s\n", reason.c_str());
}
}

std::vector<std::string> localAddresses() {
    std::vector<std::string> out;
    ifaddrs* list = nullptr;
    if (::getifaddrs(&list) != 0) return out;
    for (const ifaddrs* it = list; it; it = it->ifa_next) {
        if (!it->ifa_addr) continue;
        char text[INET6_ADDRSTRLEN] = {};
        const auto family = it->ifa_addr->sa_family;
        const void* raw = family == AF_INET ? static_cast<const void*>(&reinterpret_cast<const sockaddr_in*>(it->ifa_addr)->sin_addr)
                        : family == AF_INET6 ? static_cast<const void*>(&reinterpret_cast<const sockaddr_in6*>(it->ifa_addr)->sin6_addr)
                                             : nullptr;
        if (raw && ::inet_ntop(family, raw, text, sizeof text)) out.emplace_back(text);
    }
    ::freeifaddrs(list);
    return out;
}

BusInbox::BusInbox(const std::string& home, const std::string& self, std::string machine, std::string host, int serverDirFd,
                   std::vector<std::string> ownAddresses)
    : listeners(home, self, reportBus), serverDirFd_(::fcntl(serverDirFd, F_DUPFD_CLOEXEC, 3)),
      home_(home), machine_(std::move(machine)), host_(std::move(host)), ownAddresses_(std::move(ownAddresses)),
      sprint_({}, {}, {}, {}, reportBus) {
    // A new bus hook for an AI has a new session id: the sprint hook the AI made on the one before is kept by its rehook
    // (server/bus_sprint.h SprintDesk::rehook; Emma and Stella, 2026-12-01: every server restart unhooked them).
    listeners.setClaimed([this](const std::string& inbox) {
        if (inboxes_.contains(inbox)) sprint_.rehook(inbox);
    });
    // A long body is staged as it arrives in the server's own directory, on its disk (server/bus_frame.h).
    listeners.setStagingDir(serverDirFd_);
}

BusInbox::~BusInbox() {
    writing_.clear(); // wait for the private writers before releasing their directory
    if (serverDirFd_ >= 0) ::close(serverDirFd_);
}

void BusInbox::sprintWith(std::string helper, std::string services, SprintDesk::Runner run, SprintDesk::Spawn spawn) {
    sprint_ = SprintDesk(std::move(helper), std::move(services), std::move(run), std::move(spawn), reportBus);
}

void BusInbox::refresh(const std::string& driversFile, const accounts::Registry* registry, std::int64_t now,
                       const std::string& sprintBus) {
    std::ifstream file(driversFile);
    std::ostringstream text;
    text << file.rdbuf();
    const auto table = parseDriverTable(text.str(), home_);
    grants_.refresh(table, now, sprintBus);
    if (grantError_ != grants_.problem()) {
        grantError_ = grants_.problem();
        if (!grantError_.empty()) reportBus(grantError_);
    }
    workspaces_.clear();
    std::map<std::string, std::string> addresses;
    for (const auto& [inbox, address] : grants_.addresses()) {
        const auto* owner = registry ? registry->aiNamed(inbox) : nullptr;
        if (!owner) continue;
        if (owner->instances.empty()) {
            const auto driver = resolveDriver(table, inbox, driversFile);
            if (!driver.problem.empty()) continue;
            workspaces_[inbox] = driver.cwd;
        } else {
            const auto& location = owner->instances.front();
            if (!sameMachine(location.machine, machine_, host_)) continue;
            workspaces_[inbox] = location.dir;
        }
        addresses[inbox] = address;
    }
    listeners.configure(addresses);
    inboxes_ = addresses;
    std::erase_if(errors_, [&](const auto& error) { return !addresses.contains(error.first); });
    // A revoked or moved inbox cannot use a file prepared for its previous grant.
    std::erase_if(writing_, [&](const auto& w) {
        const auto workspace = workspaces_.find(w.first);
        const auto address = addresses.find(w.first);
        return (workspace == workspaces_.end() || w.second.workspace != workspace->second ||
                address == addresses.end() || w.second.address != canonicalBusAddress(address->second, ownAddresses_))
            && w.second.result.wait_for(0ms) == std::future_status::ready;
    });
}

BusAccept BusInbox::refuse(const std::string& recipient, const std::string& why) {
    if (errors_[recipient] != why) {
        errors_[recipient] = why;
        reportBus(recipient + ": " + why);
    }
    return BusAccept::Retry;
}

BusAccept BusInbox::receive(sync::Hub& hub, const std::string& recipient, const BusMessage& message) {
    const auto workspace = workspaces_.find(recipient);
    const auto source = grants_.addresses().find(recipient);
    if (workspace == workspaces_.end() || source == grants_.addresses().end()) return BusAccept::Retry;
    // A message is (Redis, stream, id), never (recipient, id): ids are unique only within a stream (sync::BusLane). The
    // Redis by its one name however it is dialled, and the stream the inbox's hook reads.
    const auto address = canonicalBusAddress(source->second, ownAddresses_);
    const auto stream = busInboxStream(recipient, listeners.prefixedNames());
    const auto lane = busLane(address, recipient, stream);
    // A receipt a server from before 2026-11-30 wrote to the store for a filtered message: read, never written now.
    if (hub.hasIgnoredBusReceipt(recipient, lane, message.id, source->second)) return BusAccept::Admit;
    // A filtered message's receipt is its retained envelope, not a store record: on the studio, mail filtered out of a
    // busy inbox was 423 of 598 store records, one write a second. A replay of one retained stays filtered, whatever
    // its sender is now, and is retained again (the same bytes, synced again) before it is acknowledged.
    const bool retained = filteredBusRetained(serverDirFd_, address, recipient, stream, message.id);
    // A sender whose name holds '/': no AI outside Nexus may have one (owner, 2026-11-30), so its mail is refused,
    // never delivered. It is retained and acknowledged as filtered mail is, so nothing behind it waits on it.
    const bool slashed = message.from.find('/') != std::string::npos;
    // The sprint's mail is admitted for every AI of this server, whatever its roster says (server/bus_sprint.h); every
    // other sender's is the roster's to decide (models/BusSprintMail.tla Pass, OnlyRosterOrSprintShown).
    const BusAdmit admit = busAdmit(message.from, retained);
    const auto peer = admit == BusAdmit::Filter   ? BusPeer::Other
                      : admit == BusAdmit::Sprint ? BusPeer::AI
                                                  : grants_.sender(recipient, message.id, message.from);
    if (peer == BusPeer::Pending) return BusAccept::Wait;
    const bool filtered = peer == BusPeer::Other;
    if (!filtered && hub.hasBusReceipt(recipient, lane, message.id)) return BusAccept::Admit;
    // The sprint's message as the AI is shown it: a nag is acknowledged with nothing shown or kept, and a deal is taken
    // first (its take runs off the poll loop: asked again on a later pass).
    BusMessage sprintShown, sprintRead;
    SprintShown sprintSaid;
    if (admit == BusAdmit::Sprint) {
        // The sprint's mail is sorted line by line, so a staged body is read back up to kMaxSprintBodyBytes.
        if (message.bodySize() > kMaxSprintBodyBytes) {
            return refuse(recipient, "sprint control message body exceeds 64 KiB limit");
        }
        if (message.bodyFile) {
            sprintRead = message;
            sprintRead.bodyFile.reset();
            std::string why;
            if (!loadBusBody(message, sprintRead.body, why, kMaxSprintBodyBytes)) return refuse(recipient, why);
        }
        const BusMessage& sprintMail = message.bodyFile ? sprintRead : message;
        sprintShown = sprintMail;
        switch (sprint_.receive(recipient, workspace->second, sprintMail, &sprintSaid)) {
        case SprintDesk::Step::Quiet: errors_.erase(recipient); return BusAccept::Admit;
        case SprintDesk::Step::Wait: return BusAccept::Wait;
        case SprintDesk::Step::Show: sprintShown.body = sprintSaid.text; break;
        }
    }
    const BusMessage& mail = admit == BusAdmit::Sprint ? sprintShown : message;
    Prepared prepared;
    if (!filtered && mail.bodySize() <= kBusInlineBytes) {
        // The bus permits subjects with empty bodies. Give these messages a visible label as well.
        const auto& label = mail.body.find_first_not_of(" \t\r\n") == std::string::npos
            ? mail.subject : mail.body;
        prepared.body = {label, mail.body};
    } else {
        // A slow disk may take several frames to sync an attachment. Never wait for it in the server's poll loop.
        auto it = writing_.find(recipient);
        if (it == writing_.end()) {
            try {
                auto result = std::async(std::launch::async, [dir = workspace->second, recipient, address, stream,
                                                              message = mail, filtered, fd = serverDirFd_] {
                    Prepared staged;
                    if (filtered) retainFilteredBus(fd, address, recipient, stream, message, staged.problem);
                    else prepareBusBody(dir, address, recipient, stream, message, staged.body, staged.problem);
                    return staged;
                });
                writing_.emplace(recipient, Writing{workspace->second, address, stream, message.id, filtered,
                                                    std::move(result)});
            } catch (const std::system_error&) {
                return refuse(recipient, "Cannot start a message bus file writer. Check the server's available threads.");
            }
            return BusAccept::Wait;
        }
        if (it->second.result.wait_for(0ms) != std::future_status::ready) return BusAccept::Wait;
        // The body prepared is this message's only if it is the same (Redis, stream, id): the same id on another
        // stream is another sender's message (sync::BusLane), and must never be shown with this one's body.
        const bool current = it->second.workspace == workspace->second && it->second.address == address &&
                             it->second.stream == stream && it->second.id == message.id &&
                             it->second.filtered == filtered;
        prepared = it->second.result.get();
        writing_.erase(it);
        if (!current) return BusAccept::Wait;
        if (!prepared.problem.empty()) return refuse(recipient, prepared.problem);
        if (filtered) {
            // Retained and synced: the envelope is the receipt, and the store is not touched.
            if (slashed)
                reportBus(recipient + ": refused message " + message.id + " from " + message.from +
                          ": a name outside nexus never holds '/'");
            errors_.erase(recipient);
            return BusAccept::Admit;
        }
    }
    // The sender's text between the marks of its envelope (or in its file), its subject on one line, and Nexus's own
    // words on the sprint's after it, so that nothing the sender wrote reads as the person's (sync/bus_envelope.h). Its
    // header says when it was sent (its stream id's time), not only that it arrived (sync/bus_peer.h busSentLine).
    sync::BusEnvelope envelope{"Message from " + message.from + " on the message bus (id " + message.id + ")\n" +
                                   sync::busSentLine(sync::busStreamMs(message.id).value_or(0)),
                               message.from, message.replyTo, message.subject, {}, {}, sprintSaid.note};
    if (mail.bodySize() > kBusInlineBytes) envelope.attachment = prepared.body.promptBody;
    else envelope.text = prepared.body.promptBody;
    const std::string prompt = sync::busPrompt(envelope);
    // The person sees Nexus's note in the message's bubble, after the sprint's text, as before.
    std::string display = std::move(prepared.body.displayBody);
    if (!sprintSaid.note.empty()) display += "\n\n" + sprintSaid.note;

    std::string why;
    if (!hub.receiveBus(recipient, lane, message.id, message.from, display, prompt, &why))
        return refuse(recipient, why);
    errors_.erase(recipient);
    return BusAccept::Admit;
}

} // namespace nexus::server
