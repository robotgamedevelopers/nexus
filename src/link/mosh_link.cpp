#include "link/mosh_link.h"

#include <arpa/inet.h>
#include <poll.h>
#include <sys/socket.h>

#include <exception>
#include <optional>
#include <stdexcept>

// mosh's headers, as its own programs include them (src/frontend/mosh-server.cc). They bring `using namespace`
// declarations of their own, so they stay in this file. networktransport-impl.h uses fatal_assert without including
// its header, as mosh's own files include it first.
#include "fatal_assert.h"
#include "networktransport-impl.h"
#include "timestamp.h"

#include "sync/pacer.h"

namespace nexus::link {

namespace {

using ServerTransport = Network::Transport<sync::Sessions, sync::Actions>;
using ClientTransport = Network::Transport<sync::Actions, sync::Sessions>;

// Runs one call into mosh: false, with what it threw, on an exception. mosh throws NetworkException for the socket,
// CryptoException for a packet that does not authenticate, and our states throw BadDiff or std::logic_error.
template <class F>
bool guarded(F&& f, std::string* why) {
    try {
        f();
        return true;
    } catch (const Network::NetworkException& e) {
        if (why != nullptr)
            *why = std::string("network: ") + e.what();
    } catch (const Crypto::CryptoException& e) {
        if (why != nullptr)
            *why = std::string("crypto: ") + e.what();
    } catch (const std::exception& e) {
        if (why != nullptr)
            *why = e.what();
    }
    return false;
}

} // namespace

void freezeClock() {
    freeze_timestamp();
}

std::uint64_t clockMs() {
    return frozen_timestamp();
}

// Both ends start from the empty states (mosh's state 0, which each end assumes the other holds); the server's sessions
// are its first change.
// Every state the server's end holds is in the link's format, so each diff mosh takes is written in it.
static sync::Sessions inFormat(sync::Sessions state, std::uint32_t format) {
    state.setFormat(format);
    return state;
}

// The actions up, as schema's tables (sync/actions.h).
static sync::Actions actionsFrom(std::uint64_t next, bool trackClose = false) {
    sync::Actions actions(next);
    if (trackClose) {
        actions.trackClose();
    }
    return actions;
}

// The server's end hands mosh the pacer's step, never the hub's state itself (sync/pacer.h): every diff mosh makes is
// from a state it sent, each of which the pacer was told of after the tick that sent it, so each fits one frame.
struct ServerSession::Impl {
    std::uint32_t format;
    sync::Sessions initialMine;
    sync::Actions initialRemote;
    ServerTransport transport;
    sync::Applier applier;
    sync::Pacer pacer;
    bool stopping = false;
    Impl(const sync::Sessions& state, std::uint64_t applied, std::uint64_t next, std::uint32_t f,
         const std::string& address)
        : format(f), initialMine(inFormat(sync::Sessions(), f)), initialRemote(actionsFrom(next, true)),
          transport(initialMine, initialRemote, address.empty() ? nullptr : address.c_str(), nullptr),
          applier(applied), pacer(initialMine) {
        pacer.target(inFormat(state, format));
        transport.set_current_state(pacer.step());
    }
    // Before each tick: what mosh's receiver acknowledged, and the step from there.
    void pace() {
        if (stopping) {
            return;
        }
        pacer.acknowledged(transport.get_sent_state_acked());
        transport.set_current_state(pacer.step());
    }
    // After each tick: the state mosh sent, if it sent a new one (its current state, which pace() set). mosh numbers
    // its shutdown ~0, which is no state.
    void record(std::uint64_t before) {
        const std::uint64_t last = transport.get_sent_state_last();
        if (!stopping && last != before && last != ~std::uint64_t(0)) {
            pacer.sent(last, pacer.step());
        }
    }
};

ServerSession::ServerSession(const sync::Sessions& state, std::uint64_t applied, std::uint64_t next,
                             std::uint32_t format, const std::string& address) {
    std::string why;
    if (!guarded([&] { impl_ = std::make_unique<Impl>(state, applied, next, format, address); }, &why))
        throw std::runtime_error("no UDP port for the session (mosh binds one of 60001 to 60999): " + why);
}

ServerSession::~ServerSession() = default;

std::string ServerSession::port() const {
    return impl_->transport.port();
}

std::string ServerSession::address() const {
    const std::vector<int> fds = impl_->transport.fds();
    if (fds.empty())
        return std::string();
    sockaddr_storage local{};
    socklen_t length = sizeof local;
    if (getsockname(fds.front(), reinterpret_cast<sockaddr*>(&local), &length) != 0)
        return std::string();
    char text[INET6_ADDRSTRLEN] = {};
    const void* at = local.ss_family == AF_INET6 ?
        static_cast<const void*>(&reinterpret_cast<const sockaddr_in6*>(&local)->sin6_addr) :
        static_cast<const void*>(&reinterpret_cast<const sockaddr_in*>(&local)->sin_addr);
    return inet_ntop(local.ss_family, at, text, sizeof text) != nullptr ? std::string(text) : std::string();
}

std::string ServerSession::key() const {
    return impl_->transport.get_key();
}

std::vector<int> ServerSession::fds() const {
    return impl_->transport.fds();
}

bool ServerSession::receive(std::string* why) {
    freeze_timestamp();     // what it hears is stamped now, never at the clock of a pass that waited long
    return guarded([&] { impl_->transport.recv(); }, why);
}

bool ServerSession::waiting() const {
    std::vector<pollfd> fds;
    for (const int fd : impl_->transport.fds())
        fds.push_back(pollfd{fd, POLLIN, 0});
    return !fds.empty() && ::poll(fds.data(), static_cast<nfds_t>(fds.size()), 0) > 0;
}

std::vector<sync::Action> ServerSession::take(std::string* problem) {
    std::vector<sync::Action> fresh;
    std::string diff;
    if (!guarded([&] { diff = impl_->transport.get_remote_diff(); }, problem))
        return fresh;
    if (diff.empty())
        return fresh;
    std::vector<sync::Action> actions;
    // No count of what a later window's actions held that this server does not know: these bytes are mosh's own,
    // re-encoded from the actions it kept, where an unknown field is already gone and an unknown kind is Unknown,
    // which the hub counts and refuses with its reason (Hub::apply). What a later end sends that this build does not
    // know is counted and logged on the window's end only, for the state it receives.
    const bool parsed = guarded([&] { actions = sync::Actions::parse(diff); }, problem);
    sync::wipeBytes(diff);  // it may hold a secret answer's value
    if (!parsed)
        return fresh;
    return impl_->applier.apply(actions, problem);
}

std::uint32_t ServerSession::format() const {
    return impl_->format;
}

void ServerSession::setState(const sync::Sessions& state) {
    impl_->pacer.target(inFormat(state, impl_->format));
    impl_->pace();
}

bool ServerSession::tick(std::string* why) {
    impl_->pace();
    const std::uint64_t before = impl_->transport.get_sent_state_last();
    const bool ok = guarded([&] { impl_->transport.tick(); }, why);
    impl_->record(before);
    if (!ok) {
        return false;
    }
    const std::string problem = impl_->stopping ? std::string() : impl_->pacer.problem();
    if (!problem.empty()) {
        if (why != nullptr) {
            *why = problem;
        }
        return false;
    }
    return true;
}

int ServerSession::waitMs() {
    return impl_->transport.wait_time();
}

bool ServerSession::ended() const {
    return impl_->transport.counterparty_shutdown_ack_sent();
}

std::uint64_t ServerSession::heardMsAgo() const {
    const std::uint64_t now = frozen_timestamp();
    const std::uint64_t heard = impl_->transport.get_latest_remote_state().timestamp;
    return now > heard ? now - heard : 0;
}

void ServerSession::shutdown() {
    impl_->stopping = true;
    impl_->initialRemote.close();
    impl_->transport.start_shutdown();
}

bool ServerSession::shutdownDone() const {
    return impl_->transport.shutdown_acknowledged() || impl_->transport.shutdown_ack_timed_out();
}

bool ServerSession::shutdownAcknowledged() const {
    return impl_->transport.shutdown_acknowledged();
}

std::uint64_t ServerSession::applied() const {
    return impl_->applier.applied();
}

void ServerSession::commit(std::uint64_t through) {
    impl_->applier.commit(through);
}

std::uint64_t ServerSession::durable() const {
    return impl_->applier.durable();
}

struct ClientSession::Impl {
    std::optional<sync::ActionOutbox> outbox;
    sync::Actions initialMine;
    sync::Sessions initialRemote;
    ClientTransport transport;
    std::uint64_t lastStateNum = 0;
    std::uint64_t lastStateAt = 0;
    Impl(const std::string& key, const std::string& ip, const std::string& port, std::uint64_t next,
         std::uint32_t format)
        : initialMine(actionsFrom(next)), initialRemote(inFormat(sync::Sessions(), format)),
          transport(initialMine, initialRemote, key.c_str(), ip.c_str(), port.c_str()) {}
};

ClientSession::ClientSession(const std::string& key, const std::string& ip, const std::string& port,
                             std::uint64_t next, std::uint32_t format, bool durableAck) {
    std::string why;
    if (!guarded([&] { impl_ = std::make_unique<Impl>(key, ip, port, next, format); }, &why))
        throw std::runtime_error("cannot start the session with " + ip + " port " + port + ": " + why);
    if (durableAck) impl_->outbox.emplace(next);
}

ClientSession::~ClientSession() = default;

std::vector<int> ClientSession::fds() const {
    return impl_->transport.fds();
}

bool ClientSession::receive(std::string* why) {
    const bool ok = guarded([&] { impl_->transport.recv(); }, why);
    const std::uint64_t num = impl_->transport.get_remote_state_num();
    // mosh numbers its shutdown instruction ~0ULL (transportsender-impl.h): it ends the session, and is not a state.
    if (num != 0 && num != ~std::uint64_t(0)) {
        if (ok && impl_->outbox) impl_->outbox->observe(state());
        impl_->lastStateNum = num;
        impl_->lastStateAt = impl_->transport.get_latest_remote_state().timestamp;
    }
    return ok;
}

std::uint64_t ClientSession::add(sync::Action action) {
    auto& state = impl_->transport.get_current_state();
    const auto num = state.add(std::move(action));
    if (impl_->outbox) impl_->outbox->retain(state.held().back());
    return num;
}

const sync::Sessions& ClientSession::state() const {
    return impl_->transport.get_latest_remote_state().state;
}

std::uint64_t ClientSession::stateNum() const {
    return impl_->lastStateNum;
}

std::uint64_t ClientSession::heardAtMs() const {
    return impl_->lastStateAt;
}

std::uint64_t ClientSession::heardMsAgo() const {
    const std::uint64_t at = impl_->lastStateNum > 0 ? impl_->lastStateAt :
        impl_->transport.get_latest_remote_state().timestamp;
    const std::uint64_t now = frozen_timestamp();
    return now > at ? now - at : 0;
}

bool ClientSession::allAcknowledged() const {
    if (impl_->outbox) return impl_->outbox->held().empty();
    return transportAcknowledged();
}

bool ClientSession::transportAcknowledged() const {
    // mosh subtracts the acknowledged state from the current one on every tick (rationalize_states): what is left
    // is what the server has not acknowledged.
    return impl_->transport.get_current_state().held().empty();
}

std::uint64_t ClientSession::firstUnacknowledged() const {
    if (impl_->outbox) return impl_->outbox->first();
    return impl_->transport.get_current_state().first();
}

std::vector<sync::Action> ClientSession::unacknowledged() const {
    if (impl_->outbox) return impl_->outbox->held();
    return impl_->transport.get_current_state().held();
}

bool ClientSession::serverEnded() const {
    return impl_->transport.counterparty_shutdown_ack_sent();
}

bool ClientSession::tick(std::string* why) {
    return guarded([&] { impl_->transport.tick(); }, why);
}

int ClientSession::waitMs() {
    return impl_->transport.wait_time();
}

void ClientSession::shutdown() {
    impl_->transport.start_shutdown();
}

bool ClientSession::shutdownDone() const {
    return impl_->transport.shutdown_acknowledged() || impl_->transport.shutdown_ack_timed_out();
}

} // namespace nexus::link
