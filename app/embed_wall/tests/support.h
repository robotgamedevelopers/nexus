// Shared pieces of the functional tests and the model-run driver: temporary roots, listeners that count who reached
// them (the outside oracles), collecting a child's output, and the machine's non-loopback address.
#pragma once

#include "embed_wall.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace embed_test {

std::string make_root(const std::string& tag);  // a fresh 0700 directory under /tmp, real path
void remove_tree(const std::string& path);
bool write_file(const std::string& path, const std::string& text, unsigned mode);
bool read_file(const std::string& path, std::string& out);
bool copy_file(const std::string& from, const std::string& to, unsigned mode);
bool file_exists(const std::string& path);
std::string nonce();
std::string self_dir();  // directory of the running executable

// The first up, non-loopback IPv4 address of this machine (it stands for "another host": the wall must not reach it
// even on an allowed port), or "".
std::string other_host_address();

// A TCP listener that counts connections and keeps what each sent. `reply` is sent to each client after its first
// line, when not empty.
class Listener {
public:
    ~Listener();
    bool start(const std::string& addr, std::uint16_t port, std::string reply = {});
    void stop();
    std::uint16_t port() const { return port_; }
    int hits() const { return hits_.load(); }
    std::string received() const;

private:
    void loop();
    int fd_ = -1;
    int wake_[2] = {-1, -1};
    std::uint16_t port_ = 0;
    std::string reply_;
    std::thread thread_;
    std::atomic<int> hits_{0};
    mutable std::mutex mu_;
    std::string received_;
};

// A UDP socket that counts datagrams.
class UdpSink {
public:
    ~UdpSink();
    bool start(const std::string& addr, std::uint16_t port);
    int hits();  // drains what has arrived

private:
    int fd_ = -1;
    int hits_ = 0;
};

struct Collected {
    std::string out;
    std::string err;
    int status = -1;
    bool exited = false;
    bool timed_out = false;
    int limit_ms = 0;
};

// Writes `input` to the child's stdin (then closes it unless keep_open), reads stdout and stderr until both end or
// `limit_ms` passes (then kills the child: a timeout, named as one), and reaps it.
Collected collect(nexus::app::embed_wall::WrappedSpawn& s, const std::string& input, bool keep_open, int limit_ms,
                  const std::function<bool(const std::string& out_so_far)>& done = nullptr);

// Runs argv with no wall (the control run), the same descriptors as a walled one.
Collected run_unwalled(const std::vector<std::string>& argv, const std::vector<std::string>& env, int limit_ms,
                       const std::string& cwd = {});

}  // namespace embed_test
