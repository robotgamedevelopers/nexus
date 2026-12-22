// The Prax window tracer, v2's side (THROWAWAY; see NOTES.md): the window child's handshake and receive loop, the pair
// channel transport, WindowSync and the IOSurface bridge, as app/engine/engine.cpp's run_unified_l6_side window branch
// has them (L6SyncTransport and L6WindowHandler are in an anonymous namespace there, so they are copied here), with
// UnifiedWindowEngine taken out and a tracer::WindowApp put in its place.

#include "v2_side.h"

#include "app/runtime/abi.h"
#include "app/runtime/loader.h"
#include "app/runtime/runtime.h"
#include "core/interface/interface.h"
#include "core/platform/platform.h"
#include "gpu_bridge.h"
#include "sync.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace tracer {

namespace {

namespace runtime = nexus::app::runtime;
namespace sync = nexus::app::sync;
namespace store = nexus::app::store;
namespace ci = nexus::core::interface;
using nexus::core::platform::Code;
using nexus::core::platform::Handle;
using nexus::core::platform::Status;

struct BorrowedHandle {
    explicit BorrowedHandle(nexus::core::platform::native_handle raw) : handle(raw) {}
    BorrowedHandle(const BorrowedHandle&) = delete;
    BorrowedHandle& operator=(const BorrowedHandle&) = delete;
    ~BorrowedHandle() { (void)handle.release(); }
    Handle handle;
};

void writeError(NexusAppRunOptions* options, const std::string& msg) {
    if (!options) return;
    const std::size_t cap = sizeof(options->error_buf) - 1;
    const std::size_t n = std::min(cap, msg.size());
    if (n > 0) std::memcpy(options->error_buf, msg.data(), n);
    options->error_buf[n] = '\0';
    std::fprintf(stderr, "prax-window-tracer: %s\n", msg.c_str());
}

// engine.cpp's L6SyncTransport, copied: core only relays app.pair.* messages between the two children of one pair.
class PairTransport final : public sync::ChannelTransport {
public:
    PairTransport(runtime::AppHost& host, const Handle& conn) : host_(host), conn_(conn) {}

    static bool handles(const ci::Channel& ch) {
        return ch.name == wireName(sync::kChannelState) || ch.name == wireName(sync::kChannelCmd) ||
               ch.name == wireName(sync::kChannelBlob);
    }

    Status accept(const ci::Channel& ch) {
        if (ch.op != ci::ChannelOp::data || ch.payload.empty()) return Status{};
        if (ch.id != wireId(ch.name)) return Status{Code::invalid, 0, "tracer sync: wrong channel id"};
        auto& queue = incoming_[ch.name];
        if (ch.payload.size() > sync::kMaxFrameBytes + kChunkBytes - queue.bytes)
            return Status{Code::too_long, 0, "tracer sync: receive queue exceeded for " + ch.name};
        queue.chunks.push_back(ch.payload);
        queue.bytes += ch.payload.size();
        return Status{};
    }

    sync::Status send(const std::string& channel, const void* data, std::size_t size) override {
        const auto name = wireName(channel);
        const auto id = wireId(name);
        if (id == 0) return sync::Status::make(sync::Code::Failed, "tracer sync: unknown channel " + channel);
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        while (size != 0) {
            const auto n = std::min(size, kChunkBytes);
            ci::Channel ch{ci::ChannelOp::data, id, name, {}, {bytes, bytes + n}};
            if (host_.phase() == runtime::AppPhase::awaiting_hello) {
                beforeReady_.push_back(std::move(ch));
            } else if (const Status st = host_.send_channel(conn_, ch); !st.ok()) {
                return sync::Status::make(sync::Code::Closed, st.what);
            }
            bytes += n;
            size -= n;
        }
        return sync::Status::ok();
    }

    Status flushStartup() {
        for (const auto& ch : beforeReady_) {
            if (const Status st = host_.send_channel(conn_, ch); !st.ok()) return st;
        }
        beforeReady_.clear();
        return Status{};
    }

    sync::Status receive(const std::string& channel, void* data, std::size_t capacity, std::size_t& got) override {
        got = 0;
        const auto it = incoming_.find(wireName(channel));
        if (it == incoming_.end() || it->second.chunks.empty()) return sync::Status::ok();
        auto& queue = it->second;
        const auto& chunk = queue.chunks.front();
        got = std::min(capacity, chunk.size() - queue.offset);
        if (got == 0) return sync::Status::ok();
        std::memcpy(data, chunk.data() + queue.offset, got);
        queue.offset += got;
        queue.bytes -= got;
        if (queue.offset == chunk.size()) {
            queue.chunks.pop_front();
            queue.offset = 0;
        }
        return sync::Status::ok();
    }

private:
    static constexpr std::size_t kChunkBytes = 64u * 1024u;
    struct ReceiveQueue {
        std::deque<std::vector<std::uint8_t>> chunks;
        std::size_t offset = 0;
        std::size_t bytes = 0;
    };
    static std::string wireName(const std::string& channel) { return "app.pair." + channel; }
    static std::uint64_t wireId(const std::string& name) {
        if (name == "app.pair.sync.state") return 256;
        if (name == "app.pair.sync.cmd") return 257;
        if (name == "app.pair.sync.blob") return 258;
        return 0;
    }

    runtime::AppHost& host_;
    const Handle& conn_;
    std::vector<ci::Channel> beforeReady_;
    std::map<std::string, ReceiveQueue> incoming_;
};

std::string text(const store::Bytes& bytes) { return std::string(bytes.begin(), bytes.end()); }

class Side final : public V2Side {
public:
    Side(runtime::AppHost& host, const Handle& conn, sync::WindowSync& win) : host_(host), conn_(conn), win_(win) {}

    std::uint64_t appliedSeq() const override { return win_.applied_seq(); }
    bool ready() const override { return win_.ready(); }

    void snapshot(V2Snapshot& out) const override {
        out = V2Snapshot{};
        out.ready = win_.ready();
        out.appliedSeq = win_.applied_seq();
        std::map<std::uint64_t, V2Session> sessions;
        std::map<std::string, std::uint64_t> primaries;
        for (const auto& record : win_.list("roster")) {
            const std::string value = text(record.value);
            if (record.key == "owner") {
                out.owner = value;
            } else if (record.key.rfind("ai:", 0) == 0) {
                out.ais.push_back(record.key.substr(3));
            } else if (record.key.rfind("session:", 0) == 0) {
                std::uint64_t id = 0;
                if (!sync::parse_canonical_session_id(record.key.substr(8), id)) continue;
                sessions[id].id = id;
                sessions[id].ai = value;
            } else if (record.key.rfind("primary:", 0) == 0) {
                std::uint64_t id = 0;
                if (sync::parse_canonical_session_id(value, id)) primaries[record.key.substr(8)] = id;
            }
        }
        for (auto& [id, session] : sessions) {
            const auto primary = primaries.find(session.ai);
            session.primary = primary != primaries.end() && primary->second == id;
            std::vector<sync::SyncedTranscriptEntry> entries;
            if (sync::read_replicated_session_transcript(win_, id, session.openTurn, entries)) {
                session.entries.reserve(entries.size());
                for (auto& e : entries) {
                    V2Entry v;
                    v.kind = static_cast<int>(e.kind);
                    v.sealed = e.sealed;
                    v.continues = e.continues;
                    v.peer = e.peer;
                    v.seq = e.entry_seq;
                    v.turn = e.turn_id;
                    v.text = std::move(e.text);
                    session.entries.push_back(std::move(v));
                }
            }
            if (const auto record = win_.get(sync::kKindSessionPromptQueue, std::to_string(id))) {
                (void)sync::decode_session_prompt_queue(store::ByteSpan(record->value.data(), record->value.size()),
                                                        session.queue);
            }
            if (const auto cursor = sync::read_replicated_session_cursor(win_, id)) {
                session.hasCursor = true;
                session.activity = static_cast<int>(cursor->activity);
                session.activeAgents = cursor->active_agents;
                session.creditsOut = cursor->credits_out;
            }
            if (const auto status = sync::read_replicated_session_status(win_, id)) {
                session.hasStatus = true;
                session.driverDown = status->driver_down;
                session.signInHeld = status->sign_in_held;
                session.terminalError = status->has_terminal_error;
                session.errorCode = status->error_code;
                session.errorMessage = status->error_message;
            }
            out.sessions.push_back(std::move(session));
        }
    }

    bool submitPrompt(std::uint64_t session, const std::string& prompt, std::uint64_t* seq, std::string* why) override {
        const auto payload = sync::encode_submit_prompt_payload({std::to_string(session), prompt});
        const auto status = win_.send_command(sync::kCmdSessionSubmitPrompt,
                                              store::ByteSpan(payload.data(), payload.size()), seq);
        if (!status.is_ok() && why) *why = status.message;
        return status.is_ok();
    }

    std::vector<V2CommandDone> takeDone() override {
        std::vector<V2CommandDone> done;
        for (auto& result : win_.take_command_results())
            done.push_back({result.cmd_seq, result.accepted, result.accepted ? std::string() : text(result.payload)});
        return done;
    }

    bool acquire(std::uint32_t w, std::uint32_t h, V2Slot& out, std::string& error) override {
        return acquireSlot(true, w, h, out, error);
    }

    bool acquireGpu(std::uint32_t w, std::uint32_t h, V2Slot& out, std::string& error) override {
        return acquireSlot(false, w, h, out, error);
    }

    bool lockRead(const V2Slot& slot, const std::uint8_t** pixels, std::uint32_t* stride, std::string& error) override {
        return surface_ && surface_->lockRead(slot.index, *pixels, *stride, error);
    }

    void unlockRead(const V2Slot& slot) override {
        if (surface_) surface_->unlockRead(slot.index);
    }

    bool commit(const V2Slot& slot, std::uint64_t frame, float scale, std::string& error) override {
        using Clock = std::chrono::steady_clock;
        const auto ms = [](Clock::time_point a, Clock::time_point b) {
            return std::chrono::duration<double, std::milli>(b - a).count();
        };
        const auto began = Clock::now();
        ci::Surface surface;
        Handle handle;
        if (!surface_->commitAndExport(slot.index, frame, scale, surface, handle, error)) return false;
        const auto exported = Clock::now();
        if (Status ss = host_.submit_surface(conn_, surface, std::move(handle)); !ss.ok()) {
            error = ss.what;
            return false;
        }
        const auto submitted = Clock::now();
        if (Status hs = host_.send_heartbeat(conn_, frame); !hs.ok()) {
            error = hs.what;
            return false;
        }
        exportMs_ = ms(began, exported);
        submitMs_ = ms(exported, submitted);
        beatMs_ = ms(submitted, Clock::now());
        return true;
    }

    void commitParts(double* exportMs, double* submitMs, double* beatMs) const override {
        *exportMs = exportMs_;
        *submitMs = submitMs_;
        *beatMs = beatMs_;
    }

    std::string stateDir() const override {
        const char* dir = std::getenv("NEXUS_ENGINE_STATE_DIR");
        return dir ? dir : "";
    }

private:
    runtime::AppHost& host_;
    const Handle& conn_;
    sync::WindowSync& win_;
    // The tracer's own bridge (gpu_bridge.h), for the CPU path too. NEXUS_TRACER_SLOTS: how many IOSurfaces (v2's
    // bridge has three). NEXUS_TRACER_HALF=1: half-float RGBA slots. NEXUS_TRACER_CAP=slot: the capability file made
    // once for a slot, not once for every frame as v2's bridge makes it (the default here too).
    bool acquireSlot(bool lock, std::uint32_t w, std::uint32_t h, V2Slot& out, std::string& error) {
        if (!surface_) {
            const char* slots = std::getenv("NEXUS_TRACER_SLOTS");
            const char* half = std::getenv("NEXUS_TRACER_HALF");
            const char* cap = std::getenv("NEXUS_TRACER_CAP");
            const int n = slots != nullptr ? std::atoi(slots) : 3;
            surface_ = makeGpuBridge(static_cast<std::uint32_t>(n > 0 ? n : 3), half != nullptr && std::strcmp(half, "1") == 0,
                                     cap != nullptr && std::strcmp(cap, "slot") == 0);
        }
        if (!surface_->resize(w, h, error)) return false;
        out = V2Slot{};
        out.widthPx = w;
        out.heightPx = h;
        out.generation = surface_->generation();
        return surface_->acquire(lock, out.index, out.surface, out.bgra, out.stride, error);
    }

    std::unique_ptr<GpuBridge> surface_;
    double exportMs_ = 0, submitMs_ = 0, beatMs_ = 0;
};

Status syncStatus(const sync::Status& status) {
    if (status.is_ok()) return Status{};
    return Status{status.code == sync::Code::Closed ? Code::closed : Code::invalid, 0, "tracer sync: " + status.message};
}

// engine.cpp's L6WindowHandler, with the tracer's WindowApp where UnifiedWindowEngine was.
class Handler final : public runtime::AppHandler {
public:
    Handler(runtime::AppHost& host, const Handle& conn, PairTransport& transport, sync::WindowSync& win)
        : host_(host), conn_(conn), transport_(transport), win_(win) {}

    void setApp(WindowApp* app) { app_ = app; }

    Status on_handover(std::uint64_t generation, const std::vector<std::uint8_t>&) override {
        lastGen_ = generation;      // the tracer keeps no handover: a swap with the window up is out of its scope
        return Status{};
    }

    Status on_input(const ci::Input& in) override {
        V2Input v;
        v.kind = static_cast<int>(in.kind);
        v.modifiers = in.modifiers;
        v.keyCode = in.key_code;
        v.keySym = in.key_sym;
        v.repeated = in.repeated;
        v.composing = in.composing;
        v.text = in.text;
        v.x = in.x;
        v.y = in.y;
        v.dx = in.dx;
        v.dy = in.dy;
        v.button = in.button;
        v.scrollPhase = in.scroll_phase;
        v.focused = in.focused;
        v.widthPx = in.width_px;
        v.heightPx = in.height_px;
        v.scale = in.scale;
        if (app_) app_->onInput(v);
        return Status{};
    }

    Status on_heartbeat(const ci::Heartbeat& beat) override {
        if (Status st = host_.send_heartbeat(conn_, beat.round); !st.ok()) return st;
        return tick();
    }

    Status on_frame_tick(const ci::FrameTick& tick) override {
        V2Frame frame;
        frame.number = tick.frame_number;
        frame.widthPx = tick.width_px > 0 ? tick.width_px : 640u;
        frame.heightPx = tick.height_px > 0 ? tick.height_px : 360u;
        frame.scale = tick.scale > 0.0f ? tick.scale : 1.0f;
        frame.widthLogical = tick.width_logical;
        frame.heightLogical = tick.height_logical;
        std::string error;
        if (app_ && !app_->onFrame(frame, error)) return Status{Code::os, 0, error};
        return Status{};
    }

    Status on_channel(const ci::Channel& ch) override {
        if (PairTransport::handles(ch)) {
            if (Status st = transport_.accept(ch); !st.ok()) return st;
            return tick();
        }
        if (ch.op != ci::ChannelOp::data) return Status{};
        if (ch.name == "echo") {
            ci::Channel reply = ch;
            return host_.send_channel(conn_, reply);
        }
        if (ch.name == "nexus.runtime.drain") {
            if (Status ds = host_.begin_drain(); !ds.ok()) return ds;
            if (Status fs = host_.flush_channels(conn_); !fs.ok()) return fs;
            return host_.emit_handover(conn_, lastGen_ + 1, ch.payload);
        }
        return Status{};
    }

private:
    Status tick() {
        const auto before = win_.applied_seq();
        const bool readyBefore = win_.ready();
        const Status st = syncStatus(win_.tick());
        if (app_ && (win_.applied_seq() != before || win_.ready() != readyBefore)) app_->onSyncChanged();
        return st;
    }

    runtime::AppHost& host_;
    const Handle& conn_;
    PairTransport& transport_;
    sync::WindowSync& win_;
    WindowApp* app_ = nullptr;
    std::uint64_t lastGen_ = 0;
};

// engine.cpp's unified_engine_manifest, copied, so that check_app_manifest passes for the same core.
const NexusAppManifest* manifest() {
    static const uint32_t kReadVersions[] = {1u};
    static const uint32_t kWrittenVersions[] = {1u};
    static const NexusAppManifest kManifest = {
        static_cast<uint32_t>(sizeof(NexusAppManifest)),
        NEXUS_APP_ABI_VERSION,
        ci::kInterfaceMajor,
        0u,
        ci::kInterfaceMinor,
        ci::schema_build(),
        "2.0.0-prax-window-tracer",
        kReadVersions,
        sizeof(kReadVersions) / sizeof(kReadVersions[0]),
        kWrittenVersions,
        sizeof(kWrittenVersions) / sizeof(kWrittenVersions[0]),
        1u,
    };
    return &kManifest;
}

} // namespace

const void* tracerManifest() { return manifest(); }

int tracerRunWindow(void* raw, MakeWindowApp make) {
    auto* options = static_cast<NexusAppRunOptions*>(raw);
    if (options == nullptr) return static_cast<int>(Code::invalid);
    options->error_buf[0] = '\0';
    if (options->struct_size < sizeof(NexusAppRunOptions) || options->abi_version != NEXUS_APP_ABI_VERSION) {
        writeError(options, "tracer run_window: invalid options/ABI");
        return static_cast<int>(Code::invalid);
    }
    if (options->connection_handle == nexus::core::platform::invalid_handle) {
        writeError(options, "tracer run_window: invalid connection handle");
        return static_cast<int>(Code::invalid);
    }

    runtime::HostConfig hcfg;
    hcfg.side = ci::Side::window;
    if (Status ms = runtime::manifest_from_c(manifest(), hcfg.manifest); !ms.ok()) {
        writeError(options, ms.what);
        return static_cast<int>(ms.code);
    }
    hcfg.require_handover = (options->flags & NEXUS_APP_FLAG_EXPECT_HANDOVER) != 0u;
    hcfg.expected_held = options->expected_held;
    hcfg.heartbeat_timeout_ms = options->heartbeat_timeout_ms;

    BorrowedHandle borrowed(options->connection_handle);
    runtime::AppHost host(hcfg);
    PairTransport transport(host, borrowed.handle);

    sync::WindowOptions wopts;      // a client id of its own each run; no composer checkpoint, so no durable commands
    sync::WindowSync win(transport, wopts);
    // Cold launch advertises the lineage first, as UnifiedWindowEngine::open does; it waits in the transport until ready.
    if (const auto st = win.send_hello(); !st.is_ok()) {
        writeError(options, "tracer: WindowSync::send_hello failed: " + st.message);
        return static_cast<int>(Code::os);
    }

    Handler handler(host, borrowed.handle, transport, win);
    Side side(host, borrowed.handle, win);
    // v1's window is made before the handshake: fonts, the client policy, the tree. Core allows the handshake 5 s.
    std::unique_ptr<WindowApp> app(make(side));
    if (!app) {
        writeError(options, "tracer: the Prax window could not be made");
        return static_cast<int>(Code::os);
    }
    handler.setApp(app.get());

    if (Status s = host.handshake(borrowed.handle); !s.ok()) {
        writeError(options, s.what);
        return static_cast<int>(s.code);
    }
    while (!host.can_mark_ready()) {
        if (Status s = host.recv_once(borrowed.handle, handler); !s.ok()) {
            writeError(options, s.what);
            return static_cast<int>(s.code);
        }
    }
    if (Status s = host.mark_ready(borrowed.handle, "nexus-prax-window-tracer-ready"); !s.ok()) {
        writeError(options, s.what);
        return static_cast<int>(s.code);
    }
    if (Status st = transport.flushStartup(); !st.ok()) {
        writeError(options, st.what);
        return static_cast<int>(st.code);
    }
    while (host.phase() == runtime::AppPhase::ready || host.phase() == runtime::AppPhase::draining) {
        Status s = host.recv_once(borrowed.handle, handler);
        if (!s.ok()) {
            if (s.code == Code::closed && host.phase() == runtime::AppPhase::closed) return 0;
            writeError(options, s.what);
            return static_cast<int>(s.code);
        }
    }
    return 0;
}

} // namespace tracer
