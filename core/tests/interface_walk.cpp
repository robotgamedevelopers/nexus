// Model walk binding nexus::core::interface::Session (over real platform::local_pair sockets) to
// core/models/CoreInterfaceTrace.tla. Runs seeded protocol steps across multiple sessions and writes
// CoreInterfaceTraceData.tla. --faulty-rescueleak / --faulty-badmajor / --faulty-prehello plant faults TLC rejects.
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "interface/interface.h"
#include "walk.h"

using namespace nexus::core;
using namespace nexus::core::interface;

namespace {

std::string side_str(bool has, Side s) {
    if (!has) return "\"none\"";
    return s == Side::server ? "\"server\"" : "\"window\"";
}

void write_u32(std::uint8_t* p, std::uint32_t v) {
    p[0] = static_cast<std::uint8_t>(v & 0xFFu);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<std::uint8_t>((v >> 24) & 0xFFu);
}

bool send_raw_frame(const platform::Handle& end, const Message& msg, std::uint32_t override_len = 0, bool truncate = false) {
    std::vector<std::uint8_t> body;
    if (!encode_message(msg, kMaxFrameBytes, body).ok()) return false;
    const std::uint32_t declared = override_len > 0 ? override_len : static_cast<std::uint32_t>(body.size());
    std::uint8_t header[8] = {'N', 'I', static_cast<std::uint8_t>(msg.handle.valid() ? 0x01 : 0), 0};
    write_u32(header + 4, declared);
    if (!platform::write_all(end, header, sizeof header).ok()) return false;
    if (override_len > 0 && override_len != body.size()) return true;
    const std::size_t to_write = truncate ? (body.size() > 1 ? body.size() / 2 : 0) : body.size();
    if (to_write > 0 && !platform::write_all(end, body.data(), to_write).ok()) return false;
    if (!truncate && msg.handle.valid() && !platform::send_handle(end, msg.handle.get()).ok()) return false;
    return true;
}

struct Trace {
    std::vector<std::string> records;
    std::string phase = "awaiting_hello";
    std::uint32_t peer_major = 0;
    std::uint32_t peer_min_minor = 0;
    bool has_peer = false;
    Side peer_side = Side::server;
    std::uint64_t hello_count = 0;
    bool rescue_delivered = false;
    bool pre_hello_delivered = false;
    bool bad_frame_delivered = false;
    std::uint32_t minor = 0;
    bool new_to_old = false;   // a message of minor 1 passed between two sides that speak minor 0
    bool faulted = false;

    void sync(const Session& s) {
        phase = phase_name(s.phase());
        has_peer = s.has_peer();
        peer_side = s.peer_side();
        peer_major = has_peer ? s.peer_hello().major : 0;
        peer_min_minor = has_peer ? s.peer_hello().min_minor : 0;
        hello_count = s.hello_count();
        minor = s.agreed_minor();
    }

    void emit(const char* op, const char* kind = "msg", const char* side = "server", std::uint32_t maj = 1,
              std::uint32_t mmin = 0, std::size_t sz = 1, bool trunc = false, bool res = false, bool hdl = false, std::uint32_t hello_minor = 0) {
        records.push_back("[op |-> \"" + std::string(op) + "\", kind |-> \"" + kind + "\", side |-> \"" + side +
                          "\", major |-> " + std::to_string(maj) + ", minMinor |-> " + std::to_string(mmin) +
                          ", size |-> " + std::to_string(sz) + ", truncated |-> " + walk::boolean(trunc) +
                          ", rescue |-> " + walk::boolean(res) + ", hasHandle |-> " + walk::boolean(hdl) +
                          ", helloMinor |-> " + std::to_string(hello_minor) + ", minor |-> " + std::to_string(minor) +
                          ", newToOld |-> " + walk::boolean(new_to_old) + ", phase |-> \"" + phase + "\", peerMajor |-> " + std::to_string(peer_major) +
                          ", peerMinMinor |-> " + std::to_string(peer_min_minor) +
                          ", peerSide |-> " + side_str(has_peer, peer_side) +
                          ", helloCount |-> " + std::to_string(hello_count) +
                          ", rescueDelivered |-> " + walk::boolean(rescue_delivered) +
                          ", preHelloDelivered |-> " + walk::boolean(pre_hello_delivered) +
                          ", badFrameDelivered |-> " + walk::boolean(bad_frame_delivered) + "]");
    }
};

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    const bool f_rescue = args.faulty == "rescueleak";
    const bool f_major = args.faulty == "badmajor";
    const bool f_pre = args.faulty == "prehello";
    if (!args.faulty.empty() && !f_rescue && !f_major && !f_pre) return 2;

    constexpr std::size_t kWalkMaxFrame = 4096;
    Limits lim;
    lim.max_frame_bytes = kWalkMaxFrame;

    platform::Handle core_end, app_end;
    if (!platform::local_pair(core_end, app_end).ok()) return 1;
    Session core(Role::core, lim);
    Session app(Role::application, lim);

    Trace t;
    t.sync(core);
    t.emit("init");

    walk::Random rng(args.seed);
    while (static_cast<int>(t.records.size()) - 1 < args.steps || (!args.faulty.empty() && !t.faulted)) {
        const Phase ph = core.phase();
        if (ph == Phase::refused || ph == Phase::closed) {
            if (ph == Phase::refused) {
                t.phase = "closed";
                t.emit("close");
            }
            core_end.reset();
            app_end.reset();
            if (!platform::local_pair(core_end, app_end).ok()) return 1;
            core = Session(Role::core, lim);
            app = Session(Role::application, lim);
            t.sync(core);
            t.emit("new");
            continue;
        }

        if (ph == Phase::awaiting_hello) {
            const unsigned pick = rng.below(10);
            if (pick < 3 || (f_pre && !t.faulted && pick < 6)) {
                // Send non-hello message before handshake completes.
                Message pre;
                pre.kind = MessageKind::heartbeat;
                pre.heartbeat = {Side::server, 1};
                std::vector<std::uint8_t> enc;
                if (!encode_message(pre, kWalkMaxFrame, enc).ok()) return 1;
                if (!send_raw_frame(app_end, pre)) return 1;
                t.emit("q_msg", "msg", "server", 0, 0, enc.size());
                Message got;
                (void)core.recv(core_end, got);
                if (f_pre) {
                    t.pre_hello_delivered = true;
                    t.faulted = true;
                } else {
                    t.sync(core);
                }
                t.emit("recv");
                continue;
            }
            if (pick == 3) {
                // Oversize / zero-len / truncated frame before hello.
                const bool zero = rng.below(2) == 0;
                const bool trunc = !zero && rng.below(2) == 0;
                const std::uint32_t bad_len = zero ? 0u : (trunc ? 0u : static_cast<std::uint32_t>(kWalkMaxFrame + 1));
                Message h;
                h.kind = MessageKind::hello;
                h.hello = {Side::window, 1, 0, 0, schema_build(), 1, 1};
                std::vector<std::uint8_t> enc;
                if (!encode_message(h, kWalkMaxFrame, enc).ok()) return 1;
                if (zero) {
                    std::uint8_t hdr[8] = {'N', 'I', 0, 0, 0, 0, 0, 0};
                    if (!platform::write_all(app_end, hdr, 8).ok()) return 1;
                    t.emit("q_hello", "hello", "window", 1, 0, 0, false);
                } else if (trunc) {
                    if (!send_raw_frame(app_end, h, 0, true)) return 1;
                    app_end.reset();
                    t.emit("q_hello", "hello", "window", 1, 0, enc.size(), true);
                } else {
                    if (!send_raw_frame(app_end, h, bad_len, false)) return 1;
                    t.emit("q_hello", "hello", "window", 1, 0, bad_len, false);
                }
                Message got;
                (void)core.recv(core_end, got);
                t.sync(core);
                t.emit("recv");
                continue;
            }
            const Side side = rng.below(2) == 0 ? Side::window : Side::server;
            const std::uint32_t maj = (pick == 4 || (f_major && !t.faulted)) ? 2u : 1u;
            const std::uint32_t mmin = (maj == 1 && pick == 5) ? 2u : 0u;  // core speaks minor 1
            const std::uint32_t minor = mmin > 0 ? mmin : rng.below(3);
            Message h;
            h.kind = MessageKind::hello;
            h.hello = {side, maj, mmin, minor, schema_build(), 1, 1};
            std::vector<std::uint8_t> enc;
            if (!encode_message(h, kWalkMaxFrame, enc).ok()) return 1;
            if (!app.send(app_end, h).ok()) return 1;
            const char* sd = side == Side::window ? "window" : "server";
            t.emit("q_hello", "hello", sd, maj, mmin, enc.size(), false, false, false, minor);
            Hello accepted;
            const platform::Status hs = core.accept_hello(core_end, accepted);
            if (hs.ok()) {
                Message rep;
                if (!app.recv(app_end, rep).ok()) return 1;
                t.sync(core);
            } else if (f_major && maj == 2) {
                t.phase = "accepted";
                t.peer_major = 2;
                t.peer_min_minor = mmin;
                t.has_peer = true;
                t.peer_side = side;
                t.hello_count = 1;
                t.minor = 0;
                t.faulted = true;
            } else {
                Message rep;
                (void)app.recv(app_end, rep);
                t.sync(core);
            }
            t.emit("recv");
            continue;
        }

        // Accepted or Ready session.
        const Side peer = core.peer_side();
        const unsigned action = rng.below(12);
        if (action == 0 && ph == Phase::accepted) {
            Message r;
            r.kind = MessageKind::ready;
            r.ready = {peer, "ok"};
            std::vector<std::uint8_t> enc;
            if (!encode_message(r, kWalkMaxFrame, enc).ok()) return 1;
            if (!app.send(app_end, r).ok()) return 1;
            t.emit("q_msg", "ready", peer == Side::window ? "window" : "server", 0, 0, enc.size());
            Message got;
            if (!core.recv(core_end, got).ok()) return 1;
            t.sync(core);
            t.emit("recv");
        } else if (action == 1) {
            // Duplicate Hello must be refused.
            Message h;
            h.kind = MessageKind::hello;
            h.hello = {peer, 1, 0, 0, schema_build(), 0, 0};
            std::vector<std::uint8_t> enc;
            if (!encode_message(h, kWalkMaxFrame, enc).ok()) return 1;
            if (!send_raw_frame(app_end, h)) return 1;
            t.emit("q_hello", "hello", peer == Side::window ? "window" : "server", 1, 0, enc.size());
            Message got;
            (void)core.recv(core_end, got);
            t.sync(core);
            t.emit("recv");
        } else if (action == 2 && peer == Side::window) {
            // Test Core outbound rescue chord guard (blocked before wire).
            Message in;
            in.kind = MessageKind::input;
            in.input.kind = InputKind::key_down;
            in.input.modifiers = lim.rescue.modifiers;
            in.input.key_code = lim.rescue.key_code;
            in.input.key_sym = lim.rescue.key_sym;
            const platform::Status cs = core.send(core_end, in);
            if (cs.ok()) return 1;
            t.emit("send_in", "input", "window", 0, 0, 1, false, true);
        } else if ((action == 3 || (f_rescue && !t.faulted)) && peer == Side::window) {
            // Inject rescue chord on wire to verify receiver structural guard refuses & strips it.
            Message in;
            in.kind = MessageKind::input;
            in.input.kind = InputKind::key_down;
            in.input.modifiers = lim.rescue.modifiers;
            in.input.key_code = lim.rescue.key_code;
            std::vector<std::uint8_t> enc;
            if (!encode_message(in, kWalkMaxFrame, enc).ok()) return 1;
            if (!send_raw_frame(core_end, in)) return 1;
            t.emit("q_msg", "input", "window", 0, 0, enc.size(), false, true, false);
            Message got;
            (void)app.recv(app_end, got);
            if (f_rescue) {
                t.rescue_delivered = true;
                t.faulted = true;
                t.emit("recv");
            } else {
                t.phase = phase_name(app.phase());
                t.emit("recv");
                t.phase = "closed";
                t.emit("close");
                core_end.reset();
                app_end.reset();
                if (!platform::local_pair(core_end, app_end).ok()) return 1;
                core = Session(Role::core, lim);
                app = Session(Role::application, lim);
                t.sync(core);
                t.emit("new");
            }
        } else if (action == 4 && peer == Side::window) {
            // Surface with passed handle.
            platform::Handle s1, s2;
            if (!platform::local_pair(s1, s2).ok()) return 1;
            Message sf;
            sf.kind = MessageKind::surface;
            sf.surface = {1, 800, 600, 2.0f, SurfaceKind::shm, 3200, 1};
            sf.handle = std::move(s1);
            std::vector<std::uint8_t> enc;
            if (!encode_message(sf, kWalkMaxFrame, enc).ok()) return 1;
            if (!app.send(app_end, sf).ok()) return 1;
            t.emit("q_msg", "surface", "window", 0, 0, enc.size(), false, false, true);
            Message got;
            if (!core.recv(core_end, got).ok() || !got.handle.valid()) return 1;
            t.sync(core);
            t.emit("recv");
        } else if (action == 5 && peer == Side::window) {
            // Normal Input through Core -> App Window.
            Message in;
            in.kind = MessageKind::input;
            in.input.kind = InputKind::key_down;
            in.input.key_sym = 'a';
            std::vector<std::uint8_t> enc;
            if (!encode_message(in, kWalkMaxFrame, enc).ok()) return 1;
            if (!core.send(core_end, in).ok()) return 1;
            t.emit("send_in", "input", "window", 0, 0, enc.size(), false, false);
            Message got;
            if (!app.recv(app_end, got).ok()) return 1;
            t.emit("recv");
        } else if (action == 10 && peer == Side::window) {
            // The window answers a tick with "nothing changed": minor 1. One of minor 0 has no such answer: the app's own
            // session refuses to send it, and core refuses one written all the same.
            Message same;
            same.kind = MessageKind::surface;
            same.surface.frame_number = 2;
            same.surface.unchanged = true;
            std::vector<std::uint8_t> enc;
            if (!encode_message(same, kWalkMaxFrame, enc).ok()) return 1;
            const bool spoken = core.agreed_minor() >= 1;
            if (app.send(app_end, same).ok() != spoken) return 1;
            if (!spoken && !send_raw_frame(app_end, same)) return 1;
            t.emit("q_msg", "unchanged", "window", 0, 0, enc.size());
            Message got;
            const bool taken = core.recv(core_end, got).ok();
            if (spoken && !taken) return 1;
            t.new_to_old = t.new_to_old || (taken && !spoken);
            t.sync(core);
            t.emit("recv");
        } else if (action == 11 && peer == Side::window) {
            // Core's paste, with an image's file or without: a paste to minor 1, and not one to minor 0.
            const bool image = rng.below(2) == 0;
            platform::Handle i1, i2;
            if (!platform::local_pair(i1, i2).ok()) return 1;
            Message paste;
            paste.kind = MessageKind::input;
            paste.input.kind = InputKind::paste;
            paste.input.text = "words";
            if (image) {
                paste.input.image_bytes = 3;
                paste.handle = std::move(i1);
            }
            std::vector<std::uint8_t> enc;
            if (!encode_message(paste, kWalkMaxFrame, enc).ok()) return 1;
            const bool spoken = core.agreed_minor() >= 1;
            const bool sent = core.send(core_end, paste).ok();
            if (spoken && !sent) return 1;
            t.new_to_old = t.new_to_old || (sent && !spoken);
            t.emit("send_paste", "paste", "window", 0, 0, enc.size(), false, false, image);
            if (spoken) {
                Message got;
                if (!app.recv(app_end, got).ok() || got.handle.valid() != image) return 1;
                t.emit("recv");
            }
        } else if (action == 6) {
            // Clean close and restart.
            core_end.reset();
            app_end.reset();
            t.phase = "closed";
            t.emit("close");
            if (!platform::local_pair(core_end, app_end).ok()) return 1;
            core = Session(Role::core, lim);
            app = Session(Role::application, lim);
            t.sync(core);
            t.emit("new");
        } else {
            // Handover, channel, heartbeat, or process_request.
            Message m;
            if (peer == Side::server && action == 7) {
                platform::Handle p1, p2;
                if (!platform::local_pair(p1, p2).ok()) return 1;
                m.kind = MessageKind::process_request;
                m.process_request = {ProcessOp::lend, 42, "/bin/sh", "/tmp", {}, {}, true, 3};
                m.handle = std::move(p1);
            } else if (action == 8) {
                m.kind = MessageKind::handover;
                m.handover = {peer, 7, {1, 2, 3, 4}};
            } else {
                m.kind = MessageKind::channel;
                m.channel = {ChannelOp::data, 9, "sync", {}, {0xAA, 0xBB}};
            }
            std::vector<std::uint8_t> enc;
            if (!encode_message(m, kWalkMaxFrame, enc).ok()) return 1;
            if (!app.send(app_end, m).ok()) return 1;
            t.emit("q_msg", "msg", peer == Side::window ? "window" : "server", 0, 0, enc.size(), false, false,
                   m.handle.valid());
            Message got;
            if (!core.recv(core_end, got).ok()) return 1;
            t.sync(core);
            t.emit("recv");
        }
    }

    const std::string defs = "TraceAppMajors == {1, 2}\nTraceAppMinMinors == {0, 2}";
    return walk::write(args.out, "CoreInterfaceTraceData", t.records, defs) ? 0 : 1;
}
