// The hand-over of one hook's mail between nova-bus's --exec helper, the hook's worker and the engine loop
// (outside_bus_runner.h; models/HookHandover.tla). Three parties and no socket:
//
//   the helper  a line of sh nova-bus runs for each message, with the message on its standard input. It writes it to a
//               file `m` in a directory of its own (part.*), makes a named pipe `a` beside it, puts the directory in
//               place whole by a rename (in.*), and reads one word from the pipe: K, and it exits 0, which is nova-bus's
//               acknowledgement; anything else, or the pipe closed, and it exits nonzero: the message stays outside. One
//               cut on the way (nova-bus's 8 s) leaves nothing in place, so nothing half given is ever read.
//   the worker  pass(), at each look at the running hook (every 20 ms at most). It takes what is in place: decodes the
//               message a buffer at a time, its text in memory only up to what the bus takes (kOutsideInlineBytes) and in a
//               file past that, or when it is not text; and does what the loop asked since: keep a message's envelope
//               in a private file, put a long text where its recipient can read it, answer the helper.
//   the loop    is given the message as an event, and asks for a step or an answer by the message's number.
//
// The answer's pipe is opened for reading and writing here, so that opening never waits and writing to a helper that
// has gone is no SIGPIPE; when the server dies the pipe closes and the helper answers no. A number is answered once.
// Every loop over a long text looks at stop, so that the server's end never waits on one.
#pragma once

#include "app/engine/outside_bus.h"
#include "app/engine/walled_runner.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace nexus::app::engine {

// The helper's script and the words before it (bus::hook_command's deliver_words). It drops the bus's password from its
// environment first: no program it runs has a use for it.
[[nodiscard]] std::vector<std::string> outside_deliver_words();

// Where a message this server does not show is kept, under its state directory: a sender's that is no AI in
// bus-filtered (v1 src/server/bus_attachment.cpp retainFilteredBus), one that can never be given to its recipient, who
// is told, in bus-kept. The envelope is v1's NBUS version 1: seven fields, each a little-endian u32 length and its
// bytes (address, inbox, id, sender, reply id, subject, body).
[[nodiscard]] std::string kept_envelope_path(const std::string& state_dir, bool refused, const std::string& address,
                                             const std::string& inbox, const std::string& id);

// Test-only faults: each is a reversed witness of models/HookHandover.tla, refused by the trace walk.
enum class PortFault : std::uint8_t {
    None = 0,
    ReadPart = 1,      // a directory not yet in place is read
    AnswerAtOnce = 2,  // the helper is told yes as soon as its message is read
    KeepUnkept = 3     // a keep that failed is said to have been done
};

// The longest text from outside that goes in a prompt (v1 src/server/bus_attachment.h kBusInlineBytes); a longer one is
// whole in a file of its recipient's, which the prompt names.
inline constexpr std::size_t kOutsideInlineBytes = 4096;

class HookPort {
public:
    struct Config {
        std::string state_dir, inbox, address;
        std::uint64_t generation = 0;
        std::size_t text_limit = kOutsideInlineBytes;  // the longest text given in memory
    };
    HookPort(Config config, std::function<void(OutsideEvent)> put) : cfg_(std::move(config)), put_(std::move(put)) {}

    // The worker's. What the loop wants of the hook's process is the answer.
    ServerAsk pass(const std::string& scratch);

    // The loop's.
    void ask(ServerAsk what);
    void keep(std::uint64_t number, bool refused);
    void place(std::uint64_t number, std::string working_dir);
    void answer(std::uint64_t number, bool take);

    void set_fault_for_test(PortFault fault) { fault_ = fault; }

private:
    struct Given {
        std::string dir;
        std::shared_ptr<const bus::HookDelivery> delivery;
        bool in_file = false;
        core::platform::Handle pipe;
        bool answered = false;
    };
    struct Want {
        enum class Kind : std::uint8_t { Keep, KeepRefused, Place, Yes, No } kind = Kind::No;
        std::uint64_t number = 0;
        std::string dir;
    };
    void want(Want w);
    void look(const std::string& scratch);
    void take_in(const std::string& scratch, const std::string& name);
    bool read_message(Given& g, std::uint64_t& bytes);
    bool keep_now(const Given& g, bool refused, std::string& why);
    bool place_now(const Given& g, const std::string& working_dir, std::string& path, std::string& why);
    void put(OutsideEvent ev);

    Config cfg_;
    std::function<void(OutsideEvent)> put_;
    std::atomic<bool> stop_{false};
    std::mutex mu_;
    ServerAsk ask_ = ServerAsk::Nothing;
    std::vector<Want> wants_;
    // The worker's alone.
    std::set<std::string> seen_;
    std::map<std::uint64_t, Given> given_;
    std::uint64_t numbers_ = 0;
    PortFault fault_ = PortFault::None;
};

}  // namespace nexus::app::engine
