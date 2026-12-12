// The link between the window and nexus-server: mosh's Network::Transport (mosh 1.4.0, cmake/mosh.cmake) carrying
// nexus's two states, the person's actions up (sync/actions.h) and the sessions down (sync/sessions.h). mosh does the
// rest: UDP, AES-128-OCB with the session's key, roaming, heartbeats, pacing, fragmentation and resending by diffs.
//
// These classes keep mosh's types out of nexus's headers. mosh reads a clock it freezes (util/timestamp.h): call
// freezeClock() before each round of work. mosh's state is per process and not thread-safe (its clock, its
// compressor's buffer): one thread per process uses these classes.

#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "sync/actions.h"
#include "sync/sessions.h"

namespace nexus::link {

void freezeClock();
// mosh's frozen monotonic clock, in milliseconds: call freezeClock() first.
std::uint64_t clockMs();

// How long nexus-server keeps a session it has not heard from: its window's mosh sends at least every 3 s while it
// runs, and a window that has not heard its server for sync::kQuietMs (6 s) makes a new session anyway
// (sync/redial.h), so a session silent this long belongs to a window that is gone (crashed, killed, its machine
// asleep or off the network). The server drops it, with its key, its UDP port and its place among the links.
constexpr std::uint64_t kServerSilentMs = 30'000;

// nexus-server's end of one client's session.
class ServerSession {
public:
    // Binds a UDP port (mosh's range, 60001 to 60999) on `address` (numeric; empty: every interface; one that is not
    // this machine's: every interface, as mosh falls back) and makes the session's key. Throws
    // std::runtime_error, saying why, when no port can be bound. `applied` is the client's applied counter before this
    // session (the store's), and `next` the number the client's first action in this session has (its ClientSession's
    // `next`): a window reconnecting sends again, under their own numbers, the actions it has no acknowledgement for,
    // and those at or below `applied` are skipped. `format` is the state format the link agreed (sync/formats.h): every
    // diff to this client is written in it.
    ServerSession(const sync::Sessions& state, std::uint64_t applied = 0, std::uint64_t next = 1,
                  std::uint32_t format = sync::kStateFormat, const std::string& address = std::string());
    ~ServerSession();
    ServerSession(const ServerSession&) = delete;
    ServerSession& operator=(const ServerSession&) = delete;

    std::string port() const;
    std::string address() const;    // the numeric address the port is bound on ("::" or "0.0.0.0": every interface)
    std::string key() const;    // for the one CONNECT line only: never logged or written anywhere
    std::vector<int> fds() const;

    // Reads one datagram; call when an fd is readable. False, with why, for one mosh refused or could not read.
    bool receive(std::string* why);
    // A datagram is waiting to be read (a poll that does not wait): a server that was busy for longer than
    // kServerSilentMs reads what came meanwhile before it calls a session silent.
    bool waiting() const;
    // The actions this client sent that are new: each once, in number order (mosh's get_remote_diff, then the
    // session's Applier). `problem` says why, when a diff could not be read or was refused.
    std::vector<sync::Action> take(std::string* problem);
    void setState(const sync::Sessions& state);
    // Sends what is due. False, with why, when mosh could not.
    bool tick(std::string* why);
    int waitMs();
    bool ended() const;         // the client shut the session down, and its shutdown was acknowledged
    // Since its client was last heard (clockMs(), after freezeClock()): the latest state mosh took from it, which its
    // heartbeat renews; from the session's start until the first.
    std::uint64_t heardMsAgo() const;
    // The server's end of the session, as the server stops: mosh's shutdown, so the window learns at once that it has
    // to make a session again (link/client.h). Tick until shutdownDone(); setState is not called after it, and any
    // diff arriving from the client after it is refused without advancing mosh's acknowledgement.
    void shutdown();
    bool shutdownDone() const;  // acknowledged, or given up on
    bool shutdownAcknowledged() const;
    std::uint64_t applied() const;
    void commit(std::uint64_t through);
    std::uint64_t durable() const;
    std::uint32_t format() const;   // the state format the link agreed

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// The window's end.
class ClientSession {
public:
    // `ip` is numeric. Throws std::runtime_error, saying why, for a bad key, address or port. `next` is the number the
    // first action added gets (the server's session must be made with the same), and `format` the state format the
    // server answered with (sync/formats.h), in which every diff from it is read.
    // durableAck is true only when both Hellos opt in. Transport receipts alone then never trim
    // the suffix used for reconnect.
    ClientSession(const std::string& key, const std::string& ip, const std::string& port, std::uint64_t next = 1,
                  std::uint32_t format = sync::kStateFormat, bool durableAck = false);
    ~ClientSession();
    ClientSession(const ClientSession&) = delete;
    ClientSession& operator=(const ClientSession&) = delete;

    std::vector<int> fds() const;
    bool receive(std::string* why);
    std::uint64_t add(sync::Action action);    // its num ignored: the next number
    const sync::Sessions& state() const;        // the server's latest
    std::uint64_t stateNum() const;         // its number: 0 until the server is first heard
    std::uint64_t heardAtMs() const;        // clockMs() when the latest state arrived, or 0 before the first
    std::uint64_t heardMsAgo() const;       // since the server's latest state arrived
    bool transportAcknowledged() const;     // receipt only, for the link tests
    bool allAcknowledged() const;           // the server has acknowledged every action added
    // The number of the oldest action the server has not acknowledged (the next one's when it has acknowledged every
    // one), and those actions, in number order: what a session made again starts from and sends again.
    std::uint64_t firstUnacknowledged() const;
    std::vector<sync::Action> unacknowledged() const;
    // The server ended the session (mosh's shutdown, which this end acknowledged): it is gone.
    bool serverEnded() const;
    bool tick(std::string* why);
    int waitMs();
    void shutdown();                        // starts mosh's shutdown; tick until shutdownDone()
    bool shutdownDone() const;              // acknowledged, or given up on

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace nexus::link
