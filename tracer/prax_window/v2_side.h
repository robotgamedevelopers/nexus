// The Prax window tracer's seam (THROWAWAY; see NOTES.md). Plain C++ with no header of v1, of v2 or of Prax, so that
// each world compiles against its own headers alone: v2_side.cpp is v2's side (the application runtime's handshake and
// receive loop, the pair channel transport, WindowSync, the IOSurface bridge), and prax_window.cpp is v1's (FrameHost,
// View and Model over Prax, drawn on the CPU). What crosses is what the real port's interface must carry.

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace tracer {

// ---- down: what v2's sync replica holds, as plain values ----

struct V2Entry {
    int kind = 1;               // 0 person, 1 AI, 2 command notice (sync::SyncedTranscriptKind)
    bool sealed = true;
    bool continues = false;
    bool peer = false;
    std::uint64_t seq = 0, turn = 0;
    std::string text;
};

struct V2Session {
    std::uint64_t id = 0;
    std::string ai;
    bool primary = false;
    std::uint64_t openTurn = 0;
    std::vector<V2Entry> entries;       // the whole transcript, as v2 replicates it
    std::vector<std::string> queue;
    bool hasCursor = false;
    int activity = 0;                   // 0 idle, 1 busy, 2 working, 3 down (sync::Activity)
    std::uint32_t activeAgents = 0;
    bool creditsOut = false;
    bool hasStatus = false;
    bool driverDown = false, signInHeld = false, terminalError = false;
    std::string errorCode, errorMessage;
};

struct V2Snapshot {
    bool ready = false;
    std::uint64_t appliedSeq = 0;
    std::string owner;
    std::vector<std::string> ais;       // roster "ai:<name>", in key order
    std::vector<V2Session> sessions;    // roster "session:<id>", by id
};

struct V2CommandDone {
    std::uint64_t seq = 0;
    bool accepted = false;
    std::string reason;
};

// ---- core's messages to the window child, as plain values (core/interface/interface.h) ----

struct V2Frame {
    std::uint64_t number = 0;
    std::uint32_t widthPx = 0, heightPx = 0;
    float widthLogical = 0, heightLogical = 0, scale = 1;
};

struct V2Input {
    int kind = 1;   // 1 key_down, 2 key_up, 3 text, 4 pointer_down, 5 pointer_up, 6 pointer_move, 7 pointer_cancel,
                    // 8 scroll, 9 resize, 10 focus (interface::InputKind)
    std::uint32_t modifiers = 0, keyCode = 0, keySym = 0;
    bool repeated = false, composing = false;
    std::string text;
    float x = 0, y = 0, dx = 0, dy = 0;
    std::uint32_t button = 0, scrollPhase = 0;
    bool focused = false;
    std::uint32_t widthPx = 0, heightPx = 0;
    float scale = 1;
};

// A slot of the surface bridge: premultiplied BGRA8 (or half-float RGBA, NEXUS_TRACER_HALF). Acquired for the CPU, its
// pixels are mapped for writing (`bgra`); acquired for the GPU, nothing is mapped and `surface` is its IOSurfaceRef,
// for a Metal texture made over it. `generation` changes when the slots are made again (a new size): a texture over a
// slot of an older generation is stale.
struct V2Slot {
    std::uint32_t index = 0;
    std::uint8_t* bgra = nullptr;
    std::uint32_t stride = 0;
    std::uint32_t widthPx = 0, heightPx = 0;
    void* surface = nullptr;
    std::uint64_t generation = 0;
};

// v2's side, as v1's side uses it.
class V2Side {
public:
    virtual ~V2Side() = default;
    // The replica as it is now. Cheap to ask whether it changed: appliedSeq() and ready().
    virtual std::uint64_t appliedSeq() const = 0;
    virtual bool ready() const = 0;
    virtual void snapshot(V2Snapshot& out) const = 0;
    // session.submit_prompt. False with why when the command could not be queued.
    virtual bool submitPrompt(std::uint64_t session, const std::string& text, std::uint64_t* seq, std::string* why) = 0;
    // The commands the server answered since the last call.
    virtual std::vector<V2CommandDone> takeDone() = 0;
    // The frame's surface: a slot of the tick's size to draw into, then committed to core with the frame's number.
    virtual bool acquire(std::uint32_t widthPx, std::uint32_t heightPx, V2Slot& out, std::string& error) = 0;
    // The same for a GPU render: the slot's IOSurface, with nothing mapped.
    virtual bool acquireGpu(std::uint32_t widthPx, std::uint32_t heightPx, V2Slot& out, std::string& error) = 0;
    // A slot's pixels mapped read-only, for a PNG of what the GPU drew, and unmapped again.
    virtual bool lockRead(const V2Slot& slot, const std::uint8_t** pixels, std::uint32_t* stride, std::string& error) = 0;
    virtual void unlockRead(const V2Slot& slot) = 0;
    virtual bool commit(const V2Slot& slot, std::uint64_t frame, float scale, std::string& error) = 0;
    // The last commit's parts, milliseconds: writing the NXIO capability (a temporary file made, written and unlinked),
    // sending the surface message with its descriptor to core, and sending the heartbeat.
    virtual void commitParts(double* exportMs, double* submitMs, double* beatMs) const = 0;
    // --state-dir, as the launcher gave it to the child (NEXUS_ENGINE_STATE_DIR).
    virtual std::string stateDir() const = 0;
};

// v1's side, as v2's receive loop drives it.
class WindowApp {
public:
    virtual ~WindowApp() = default;
    virtual void onInput(const V2Input& input) = 0;
    // One frame for this tick: drawn and committed through V2Side. False with why ends the child.
    virtual bool onFrame(const V2Frame& frame, std::string& error) = 0;
    // The replica took a change from the server just now (before the frame that will show it).
    virtual void onSyncChanged() = 0;
};

using MakeWindowApp = WindowApp* (*)(V2Side& side);

// The module's manifest (a NexusAppManifest) and its window entry (options: a NexusAppRunOptions), for entry.cpp.
const void* tracerManifest();
int tracerRunWindow(void* options, MakeWindowApp make);

// prax_window.cpp
WindowApp* makePraxWindow(V2Side& side);

} // namespace tracer
