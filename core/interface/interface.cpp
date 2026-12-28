// nexus core, layer 6: the core/application interface.
#include "interface/interface.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <utility>
#include <limits>
#include <memory>

#if defined(_MSC_VER) && !defined(__clang__)
#define NEXUS_PUSH_GEN_SWITCH __pragma(warning(push)) __pragma(warning(disable : 4061 4062 4305))
#define NEXUS_POP_GEN_SWITCH __pragma(warning(pop))
#elif defined(_MSC_VER)
#define NEXUS_PUSH_GEN_SWITCH __pragma(warning(push)) __pragma(warning(disable : 4305)) _Pragma("GCC diagnostic push") _Pragma("GCC diagnostic ignored \"-Wswitch-enum\"")
#define NEXUS_POP_GEN_SWITCH _Pragma("GCC diagnostic pop") __pragma(warning(pop))
#else
#define NEXUS_PUSH_GEN_SWITCH _Pragma("GCC diagnostic push") _Pragma("GCC diagnostic ignored \"-Wswitch-enum\"")
#define NEXUS_POP_GEN_SWITCH _Pragma("GCC diagnostic pop")
#endif

NEXUS_PUSH_GEN_SWITCH
#include "gen/CoreTable.h"
NEXUS_POP_GEN_SWITCH

namespace nexus::core::interface {

namespace {

using namespace platform;
namespace wire = nexuscore;

constexpr std::uint8_t kMagic0 = 'N', kMagic1 = 'I', kFlagHandle = 0x01;
constexpr std::size_t kHeaderBytes = 8;

static_assert(int(Side::server) == int(wire::Side::Server) && int(Side::window) == int(wire::Side::Window));
static_assert(int(ChannelOp::open) == int(wire::ChannelOp::Open) && int(ChannelOp::close) == int(wire::ChannelOp::Close));
static_assert(int(ProcessOp::spawn) == int(wire::ProcessOp::Spawn) && int(ProcessOp::stop) == int(wire::ProcessOp::Stop));
static_assert(int(ProcessNoticeOp::spawned) == int(wire::ProcessNoticeOp::Spawned) &&
              int(ProcessNoticeOp::failed) == int(wire::ProcessNoticeOp::Failed));
static_assert(int(SurfaceKind::iosurface) == int(wire::SurfaceKind::IOSurface) &&
              int(SurfaceKind::dxgi) == int(wire::SurfaceKind::Dxgi));
static_assert(int(InputKind::key_down) == int(wire::InputKind::KeyDown) && int(InputKind::focus) == int(wire::InputKind::Focus) &&
              int(InputKind::paste) == int(wire::InputKind::Paste) && int(InputKind::drop) == int(wire::InputKind::Drop) &&
              int(InputKind::pointer_leave) == int(wire::InputKind::PointerLeave));

Status refuse(Code code, const std::string& what) { Status s; s.code = code; s.what = what; return s; }
bool is_blocked_input(const Limits& lim, const Input& in) {
    constexpr std::uint32_t chord_mask = mod::shift | mod::control | mod::alt | mod::super;
    const std::uint32_t req = lim.rescue.modifiers & chord_mask;
    return is_rescue_chord(in, lim.rescue) || ((in.kind == InputKind::text || in.kind == InputKind::paste) && !in.text.empty() && req != 0 && (in.modifiers & req) == req);
}

template <typename Dst, typename Src, typename MaxEnum>
bool enum_cast(Src src, Dst& dst, MaxEnum) {
    const auto raw = static_cast<std::uint8_t>(src);
    if (raw == 0 || raw > static_cast<std::uint8_t>(MaxEnum::Max)) return false;
    dst = static_cast<Dst>(raw);
    return true;
}

bool is_clipboard(InputKind k) { return k == InputKind::paste || k == InputKind::drop; }

struct Encoder {
    wire::TableWorker& w;
    bool ok = true;
    std::uint32_t minor = kInterfaceMinor;  // the reader's
    bool since(std::uint32_t m) const { return minor >= m; }
    template <typename H, typename W> void val(const H& src, W& dst) { dst = src; }
    template <typename E, typename W> void en(E src, W& dst) { ok = ok && enum_cast(src, dst, W{}); }
    void text(const std::string& src, wire::TableRef& dst) {
        if (src.empty()) return;
        const auto n = static_cast<std::int64_t>(src.size());
        if (src.size() > static_cast<std::size_t>(std::numeric_limits<std::int64_t>::max()) ||
            !wire::TableUtf8Valid(reinterpret_cast<const std::uint8_t*>(src.data()), static_cast<std::uint64_t>(n)) ||
            wire::TableStringEmplace(w, dst, src.data(), n) == nullptr) ok = false;
    }
    void bytes(const std::vector<std::uint8_t>& src, wire::TableRef& dst) {
        if (src.empty()) return;
        if (src.size() > static_cast<std::size_t>(std::numeric_limits<std::int64_t>::max())) { ok = false; return; }
        std::uint8_t* p = wire::TableBytesEmplace(w, dst, static_cast<std::int64_t>(src.size()));
        if (p == nullptr) { ok = false; return; }
        std::memcpy(p, src.data(), src.size());
    }

    template <typename List, typename AddFn> void strs(const std::vector<std::string>& src, List& dst, AddFn add) {
        for (const std::string& item : src) {
            if (auto* el = add(w, dst)) text(item, el->value); else { ok = false; return; }
        }
    }
};

struct Decoder {
    bool ok = true;
    bool since(std::uint32_t) const { return true; }  // a field the writer left out reads as its default
    template <typename H, typename W> void val(H& dst, const W& src) { dst = src; }
    template <typename E, typename W> void en(E& dst, W src) { ok = ok && enum_cast(src, dst, W{}); }
    void text(std::string& dst, const wire::TableRef& src) {
        const wire::TableStringView v = wire::TableStringAt(src);
        if (v.data != nullptr && v.length > 0) dst.assign(v.data, static_cast<std::size_t>(v.length));
    }
    void bytes(std::vector<std::uint8_t>& dst, const wire::TableRef& src) {
        const wire::TableBytesView v = wire::TableBytesAt(src);
        if (v.data != nullptr && v.length > 0) dst.assign(v.data, v.data + v.length);
    }

    template <typename List, typename AddFn> void strs(std::vector<std::string>& dst, const List& src, AddFn) {
        dst.reserve(static_cast<std::size_t>(src.count));
        for (std::int32_t i = 0; i < src.count; ++i) { std::string s; text(s, src[i].value); dst.push_back(std::move(s)); }
    }
};

template <typename V, typename H, typename W> void map_manifest(V& v, H& h, W& w) {
    v.val(h.major, w.major); v.val(h.min_minor, w.min_minor); v.val(h.minor, w.minor);
    v.val(h.schema_build, w.schema_build);
    v.val(h.min_readable_state_epoch, w.min_readable_state_epoch);
    v.val(h.current_state_epoch, w.current_state_epoch);
}
template <typename V, typename H, typename W> void map_hello(V& v, H& h, W& w) {
    v.en(h.side, w.side); v.val(h.major, w.major); v.val(h.min_minor, w.min_minor);
    v.val(h.minor, w.minor); v.val(h.schema_build, w.schema_build);
    v.val(h.min_readable_state_epoch, w.min_readable_state_epoch);
    v.val(h.current_state_epoch, w.current_state_epoch);
}
template <typename V, typename H, typename W> void map_hello_reply(V& v, H& h, W& w) {
    v.val(h.accepted, w.accepted); v.val(h.major, w.major); v.val(h.minor, w.minor); v.text(h.reason, w.reason);
}
template <typename V, typename H, typename W> void map_ready(V& v, H& h, W& w) { v.en(h.side, w.side); v.text(h.detail, w.detail); }
template <typename V, typename H, typename W> void map_heartbeat(V& v, H& h, W& w) { v.en(h.side, w.side); v.val(h.round, w.round); }
template <typename V, typename H, typename W> void map_handover(V& v, H& h, W& w) {
    v.en(h.side, w.side); v.val(h.generation, w.generation); v.bytes(h.payload, w.payload);
}
template <typename V, typename H, typename W> void map_channel(V& v, H& h, W& w) {
    v.en(h.op, w.op); v.val(h.id, w.id); v.text(h.name, w.name); v.bytes(h.payload, w.payload); v.text(h.reason, w.reason);
}
template <typename V, typename H, typename W> void map_proc_req(V& v, H& h, W& w) {
    v.en(h.op, w.op); v.val(h.process_id, w.process_id); v.text(h.executable, w.executable);
    v.strs(h.args, w.args, wire::ProcessRequestArgsAdd); v.strs(h.env, w.env, wire::ProcessRequestEnvAdd);
    v.text(h.directory, w.directory); v.val(h.held, w.held); v.val(h.descriptor_slot, w.descriptor_slot);
}
template <typename V, typename H, typename W> void map_proc_notice(V& v, H& h, W& w) {
    v.en(h.op, w.op); v.val(h.process_id, w.process_id); v.val(h.os_pid, w.os_pid); v.val(h.signaled, w.signaled);
    v.val(h.exit_code, w.exit_code); v.val(h.descriptor_slot, w.descriptor_slot); v.text(h.error, w.error);
}
template <typename V, typename H, typename W> void map_tick(V& v, H& h, W& w) {
    v.val(h.frame_number, w.frame_number); v.val(h.width_px, w.width_px); v.val(h.height_px, w.height_px);
    v.val(h.width_logical, w.width_logical); v.val(h.height_logical, w.height_logical); v.val(h.scale, w.scale);
    if (v.since(1)) {
        v.val(h.present_at_ns, w.present_at_ns); v.val(h.headroom, w.headroom); v.val(h.potential_headroom, w.potential_headroom);
        v.val(h.notch_left, w.notch_left); v.val(h.notch_top, w.notch_top); v.val(h.notch_right, w.notch_right);
        v.val(h.notch_bottom, w.notch_bottom); v.val(h.must_draw, w.must_draw);
    }
}
template <typename V, typename H, typename W> void map_surface(V& v, H& h, W& w) {
    v.val(h.frame_number, w.frame_number); v.val(h.width_px, w.width_px); v.val(h.height_px, w.height_px);
    v.val(h.scale, w.scale); v.en(h.kind, w.kind); v.val(h.stride, w.stride); v.val(h.format, w.format);
    if (v.since(1)) {
        v.val(h.unchanged, w.unchanged); v.val(h.color_space, w.color_space); v.val(h.caret_x, w.caret_x);
        v.val(h.caret_y, w.caret_y); v.val(h.caret_width, w.caret_width); v.val(h.caret_height, w.caret_height);
        v.val(h.cursor, w.cursor); v.val(h.secret_input, w.secret_input); v.val(h.text_epoch, w.text_epoch);
    }
}
template <typename V, typename H, typename W> void map_input(V& v, H& h, W& w) {
    v.en(h.kind, w.kind); v.val(h.modifiers, w.modifiers); v.val(h.key_code, w.key_code);
    v.val(h.key_sym, w.key_sym); v.val(h.repeated, w.repeated); v.val(h.composing, w.composing);
    v.text(h.text, w.text); v.val(h.x, w.x); v.val(h.y, w.y); v.val(h.dx, w.dx); v.val(h.dy, w.dy);
    v.val(h.button, w.button); v.val(h.scroll_phase, w.scroll_phase); v.val(h.focused, w.focused);
    v.val(h.width_px, w.width_px); v.val(h.height_px, w.height_px); v.val(h.scale, w.scale);
    if (v.since(1)) {
        v.val(h.clicks, w.clicks); v.val(h.scroll_lines, w.scroll_lines); v.val(h.selection_start, w.selection_start);
        v.val(h.selection_end, w.selection_end); v.strs(h.files, w.files, wire::InputFilesAdd);
        v.val(h.image_bytes, w.image_bytes); v.val(h.read_failed, w.read_failed);
    }
}

struct WireScratch {
    static constexpr std::size_t kSeg = wire::kTableSegmentSize, kSm = 32768;
    std::uint8_t* seg = nullptr; bool seg_busy = false; std::size_t seg_dirty = 0;
    std::array<std::uint8_t*, 4> sm{}; std::array<std::size_t, 4> sm_dirty{}; std::array<bool, 4> sm_busy{};
    ~WireScratch() { std::free(seg); for (auto* p : sm) std::free(p); }
    void* alloc(std::int64_t bytes) {
        if (bytes <= 0) return nullptr;
        const auto n = static_cast<std::size_t>(bytes);
        if (n == kSeg && !seg_busy) { if (!seg) seg = static_cast<std::uint8_t*>(std::calloc(1, kSeg)); if (!seg) return nullptr; seg_busy = true; seg_dirty = kSeg; return seg; }
        if (n <= kSm) for (int i = 0; i < 4; ++i) if (!sm_busy[i]) { if (!sm[i]) sm[i] = static_cast<std::uint8_t*>(std::calloc(1, kSm)); if (!sm[i]) return nullptr; sm_busy[i] = true; sm_dirty[i] = n; return sm[i]; }
        return std::calloc(1, n);
    }
    void release(void* p) {
        if (!p) return;
        if (seg && p == seg) { if (seg_dirty) std::memset(seg, 0, seg_dirty); seg_busy = false; return; }
        for (int i = 0; i < 4; ++i) if (sm[i] && p == sm[i]) { if (sm_dirty[i]) std::memset(p, 0, sm_dirty[i]); sm_busy[i] = false; return; }
        std::free(p);
    }
    template <typename B> void trim(const B& b) {
        const std::uint32_t cur = b.arena.cursor.load(std::memory_order_relaxed);
        if ((cur >> wire::kTableSegmentBits) == 0 && b.arena.segments[0].load(std::memory_order_relaxed) == seg)
            seg_dirty = (cur <= wire::kTableSlabBytes) ? std::min<std::size_t>(b.main.next, kSeg) : std::min<std::size_t>(cur, kSeg);
    }
    wire::TableAllocator allocator() {
        return {[](void* c, std::int64_t n) { return static_cast<WireScratch*>(c)->alloc(n); },
                [](void* c, void* p) { static_cast<WireScratch*>(c)->release(p); }, this};
    }
};

WireScratch& wire_scratch() { thread_local WireScratch s; return s; }

// Generated CoreTable.h union serialization checks != BodyType::None before switching on body.type.
NEXUS_PUSH_GEN_SWITCH
template <typename Builder, typename MeasureFn, typename SaveFn>
Status save_table(const Builder& b, MeasureFn measure, SaveFn save, std::size_t limit, std::vector<std::uint8_t>& out,
                  const char* label) {
    const std::int64_t need = measure(b);
    if (need <= 0) return refuse(Code::invalid, std::string(label) + ": invalid field value");
    if (static_cast<std::uint64_t>(need) > limit) return refuse(Code::too_long, std::string(label) + ": size " + std::to_string(need) + " exceeds limit " + std::to_string(limit));
    out.resize(static_cast<std::size_t>(need));
    if (save(b, out.data(), need) != need) return refuse(Code::invalid, std::string(label) + ": save failed");
    return Status{};
}
Status save_packet_table(const wire::PacketBuilder& b, std::size_t limit, std::vector<std::uint8_t>& out) {
    return save_table( b, [](const wire::PacketBuilder& x) { return wire::PacketMeasure(x); },
        [](const wire::PacketBuilder& x, std::uint8_t* p, std::int64_t n) { return wire::PacketSave(x, p, n); },
        limit, out, "encode_message");
}
NEXUS_POP_GEN_SWITCH

Status decode_packet_into(const void* data, std::size_t size, std::vector<std::uint8_t>& scratch_reg, Message& out) {
    out = Message{}; if (data == nullptr || size == 0 || size > kMaxFrameBytes) return refuse(Code::invalid, "decode_message: invalid packet size");
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    const std::int64_t need = wire::PacketLoadMeasure(bytes, static_cast<std::int64_t>(size));
    if (need <= 0 || static_cast<std::uint64_t>(need) > kMaxFrameBytes * 4u) return refuse(Code::invalid, "decode_message: corrupt or oversized packet");
    alignas(wire::kTableAlign) std::array<std::uint8_t, 4096> stack_reg;
    std::unique_ptr<std::uint8_t, void (*)(void*)> heap_reg(nullptr, &std::free);
    (void)scratch_reg;
    if (static_cast<std::size_t>(need) > stack_reg.size()) {
        heap_reg.reset(static_cast<std::uint8_t*>(std::calloc(1, static_cast<std::size_t>(need))));
        if (!heap_reg) return refuse(Code::os, "decode_message: alloc failed");
    }
    std::uint8_t* reg_ptr = static_cast<std::size_t>(need) <= stack_reg.size() ? stack_reg.data() : heap_reg.get();
    wire::TableReport report;
    const wire::Packet* pkt = wire::PacketLoad(reg_ptr, need, bytes, static_cast<std::int64_t>(size), &report);
    if (pkt == nullptr || report.damaged || report.refused) return refuse(Code::invalid, "decode_message: malformed packet body");
    const wire::Body& body = pkt->body;
    Decoder dec;
    switch (body.type) {
        case wire::BodyType::None: dec.ok = false; break;
        case wire::BodyType::Hello: out.kind = MessageKind::hello; map_hello(dec, out.hello, body.hello); break;
        case wire::BodyType::HelloReply: out.kind = MessageKind::hello_reply; map_hello_reply(dec, out.hello_reply, body.hello_reply); break;
        case wire::BodyType::Ready: out.kind = MessageKind::ready; map_ready(dec, out.ready, body.ready); break;
        case wire::BodyType::Heartbeat: out.kind = MessageKind::heartbeat; map_heartbeat(dec, out.heartbeat, body.heartbeat); break;
        case wire::BodyType::Handover: out.kind = MessageKind::handover; map_handover(dec, out.handover, body.handover); break;
        case wire::BodyType::Channel: out.kind = MessageKind::channel; map_channel(dec, out.channel, body.channel); break;
        case wire::BodyType::ProcessRequest: out.kind = MessageKind::process_request; map_proc_req(dec, out.process_request, body.process_request); break;
        case wire::BodyType::ProcessNotice: out.kind = MessageKind::process_notice; map_proc_notice(dec, out.process_notice, body.process_notice); break;
        case wire::BodyType::FrameTick: out.kind = MessageKind::frame_tick; map_tick(dec, out.frame_tick, body.frame_tick); break;
        case wire::BodyType::Surface: out.kind = MessageKind::surface; map_surface(dec, out.surface, body.surface); break;
        case wire::BodyType::Input: out.kind = MessageKind::input; map_input(dec, out.input, body.input); break;
        default: dec.ok = false; break;
    }
    return dec.ok ? Status{} : refuse(Code::invalid, "decode_message: missing or invalid body");
}

Status check_version_pair(const char* subject, std::uint32_t major, std::uint32_t min_minor, std::uint32_t minor, std::uint32_t core_major, std::uint32_t core_minor) {
    auto vt = [](std::uint32_t a, std::uint32_t b) { return std::to_string(a) + "." + std::to_string(b); };
    if (major == 0) return refuse(Code::invalid, std::string(subject) + ": interface version " + vt(major, minor) + " is invalid; set major to " + std::to_string(core_major));
    if (major != core_major) return refuse(Code::invalid, std::string(subject) + ": interface version " + vt(major, minor) + " disagrees with core version " + vt(core_major, core_minor) + "; install a build targeting core major " + std::to_string(core_major));
    if (min_minor > minor) return refuse(Code::invalid, std::string(subject) + ": min_minor " + std::to_string(min_minor) + " exceeds minor " + std::to_string(minor) + " (core " + vt(core_major, core_minor) + "); fix min_minor <= minor");
    if (min_minor > core_minor) return refuse(Code::invalid, std::string(subject) + ": interface version " + vt(major, minor) + " requires min_minor " + vt(major, min_minor) + ", newer than core " + vt(core_major, core_minor) + "; upgrade core or lower min_minor");
    return Status{};
}

Status check_state_epochs(const char* subject, std::uint64_t min_epoch, std::uint64_t cur_epoch) {
    if (min_epoch > cur_epoch) {
        return refuse(Code::invalid, std::string(subject) + ": min_readable_state_epoch " +
                                         std::to_string(min_epoch) + " exceeds current_state_epoch " + std::to_string(cur_epoch));
    }
    return Status{};
}

void handle_policy(const Message& m, bool& required, bool& allowed) {
    required = allowed = false;
    if (m.kind == MessageKind::surface) { required = allowed = !m.surface.unchanged; }
    else if (m.kind == MessageKind::input) { required = allowed = is_clipboard(m.input.kind) && m.input.image_bytes > 0; }
    else if (m.kind == MessageKind::process_request) {
        allowed = m.process_request.op != ProcessOp::stop;
        required = m.process_request.op == ProcessOp::lend;
    } else if (m.kind == MessageKind::process_notice) {
        allowed = m.process_notice.op == ProcessNoticeOp::lent ||
                  m.process_notice.op == ProcessNoticeOp::spawned || m.process_notice.op == ProcessNoticeOp::held;
        required = m.process_notice.op == ProcessNoticeOp::lent;
    }
}

bool direction_ok(Role sender, Side peer, MessageKind k) {
    if (sender == Role::core) {
        return k == MessageKind::heartbeat || k == MessageKind::handover || k == MessageKind::channel ||
               (k == MessageKind::process_notice && peer == Side::server) ||
               ((k == MessageKind::frame_tick || k == MessageKind::input) && peer == Side::window);
    }
    return k == MessageKind::ready || k == MessageKind::heartbeat || k == MessageKind::handover ||
           k == MessageKind::channel || (k == MessageKind::process_request && peer == Side::server) ||
           (k == MessageKind::surface && peer == Side::window);
}

// Whether a message has a form in `minor`: an unchanged answer, half floats, a paste and a drop came with minor 1.
bool has_form(const Message& m, std::uint32_t minor) {
    if (minor >= 1) return true;
    if (m.kind == MessageKind::surface) return !m.surface.unchanged && m.surface.format != surface_format::rgba16f;
    return m.kind != MessageKind::input || (!is_clipboard(m.input.kind) && m.input.kind != InputKind::pointer_leave);
}

void write_u32(std::uint8_t* p, std::uint32_t v) {
    p[0] = static_cast<std::uint8_t>(v & 0xFFu); p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<std::uint8_t>((v >> 16) & 0xFFu); p[3] = static_cast<std::uint8_t>((v >> 24) & 0xFFu);
}

std::uint32_t read_u32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

Status pump_bytes(const Handle& c, std::vector<std::uint8_t>& buf, std::size_t want, int timeout_ms, const char* what) {
    while (buf.size() < want) {
        std::uint8_t tmp[4096];
        const std::size_t chunk = std::min(sizeof tmp, want - buf.size());
        std::size_t got = 0;
        if (Status s = read_some_timeout(c, tmp, chunk, timeout_ms, got); !s.ok()) return s;
        if (got == 0) return refuse(Code::closed, std::string(what) + (buf.empty() ? ": closed" : ": truncated"));
        buf.insert(buf.end(), tmp, tmp + got);
    }
    return Status{};
}

}  // namespace

std::uint64_t schema_build() { return wire::BuildVersion; }

const char* kind_name(MessageKind kind) {
    switch (kind) {
        case MessageKind::hello: return "hello"; case MessageKind::hello_reply: return "hello_reply";
        case MessageKind::ready: return "ready"; case MessageKind::heartbeat: return "heartbeat";
        case MessageKind::handover: return "handover"; case MessageKind::channel: return "channel";
        case MessageKind::process_request: return "process_request"; case MessageKind::process_notice: return "process_notice";
        case MessageKind::frame_tick: return "frame_tick"; case MessageKind::surface: return "surface";
        case MessageKind::input: return "input";
    }
    return "unknown";
}

const char* phase_name(Phase phase) {
    switch (phase) {
        case Phase::awaiting_hello: return "awaiting_hello"; case Phase::accepted: return "accepted";
        case Phase::ready: return "ready"; case Phase::refused: return "refused"; case Phase::closed: return "closed";
    }
    return "unknown";
}

bool valid_rescue_chord(const RescueChord& r) {
    constexpr std::uint32_t chord_mask = mod::shift | mod::control | mod::alt | mod::super;
    return (r.key_code != 0 || r.key_sym != 0) && (r.modifiers == 0 || (r.modifiers & chord_mask) != 0);
}
bool is_rescue_chord(const Input& in, const RescueChord& r) {
    if (!valid_rescue_chord(r)) return true;
    if (in.kind != InputKind::key_down && in.kind != InputKind::key_up) return false;
    constexpr std::uint32_t chord_mask = mod::shift | mod::control | mod::alt | mod::super;
    const std::uint32_t req = r.modifiers & chord_mask;
    if (req != 0 ? (in.modifiers & req) != req : (in.modifiers & chord_mask) != 0) return false;
    return (r.key_code != 0 && in.key_code == r.key_code) || (r.key_sym != 0 && in.key_sym == r.key_sym);
}

Status check_manifest(const Manifest& m, std::uint32_t core_major, std::uint32_t core_minor) {
    if (Status s = check_version_pair("manifest", m.major, m.min_minor, m.minor, core_major, core_minor); !s.ok()) return s;
    return check_state_epochs("manifest", m.min_readable_state_epoch, m.current_state_epoch);
}

Status check_hello_reply(const Hello& sent_hello, const HelloReply& reply, std::uint32_t expected_major) {
    if (!reply.accepted) return refuse(Code::invalid, reply.reason.empty() ? "interface refused by core" : reply.reason);
    if (reply.major == 0 || reply.major != expected_major) {
        return refuse(Code::invalid, "hello_reply: core major " + std::to_string(reply.major) +
                                         " disagrees with expected major " + std::to_string(expected_major));
    }
    // Core's minor may be >= the app's min_minor (and > the app's minor when core upgrades ahead of installed apps).
    return check_version_pair("hello_reply", sent_hello.major, sent_hello.min_minor, sent_hello.minor,
                              reply.major, reply.minor);
}

Status check_state_epoch_compat(std::uint64_t cand_min, std::uint64_t cand_cur, std::uint64_t target_min, std::uint64_t target_cur) {
    if (Status s = check_state_epochs("candidate", cand_min, cand_cur); !s.ok()) return s;
    if (Status s = check_state_epochs("rollback_target", target_min, target_cur); !s.ok()) return s;
    if (cand_min > target_cur) return refuse(Code::invalid, "state_epoch: candidate min_readable_state_epoch " + std::to_string(cand_min) + " exceeds target current_state_epoch " + std::to_string(target_cur));
    if (cand_cur > target_cur) return refuse(Code::invalid, "state_epoch: candidate current_state_epoch " + std::to_string(cand_cur) + " exceeds rollback target current_state_epoch " + std::to_string(target_cur));
    if (cand_cur < target_min) return refuse(Code::invalid, "state_epoch: candidate current_state_epoch " + std::to_string(cand_cur) + " is below rollback target min_readable_state_epoch " + std::to_string(target_min));
    return Status{};
}

Status check_rollback_compat(const Manifest& candidate, const Manifest& rollback_target) {
    return check_state_epoch_compat(candidate.min_readable_state_epoch, candidate.current_state_epoch,
                                    rollback_target.min_readable_state_epoch, rollback_target.current_state_epoch);
}

Status encode_manifest(const Manifest& m, std::vector<std::uint8_t>& out) {
    WireScratch& sc = wire_scratch();
    wire::ManifestBuilder b(sc.allocator());
    Encoder enc{b.main};
    map_manifest(enc, m, *b.GetRoot());
    Status st = !enc.ok ? refuse(Code::invalid, "encode_manifest: invalid field") : save_table(
        b, [](const wire::ManifestBuilder& x) { return wire::ManifestMeasure(x); },
        [](const wire::ManifestBuilder& x, std::uint8_t* p, std::int64_t n) { return wire::ManifestSave(x, p, n); },
        kMaxFrameBytes, out, "encode_manifest");
    sc.trim(b);
    return st;
}

Status decode_manifest(const void* data, std::size_t size, Manifest& out) {
    out = Manifest{}; if (data == nullptr || size == 0 || size > kMaxFrameBytes) return refuse(Code::invalid, "decode_manifest: bad size");
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    const std::int64_t need = wire::ManifestLoadMeasure(bytes, static_cast<std::int64_t>(size));
    if (need <= 0) return refuse(Code::invalid, "decode_manifest: corrupt manifest");
    std::vector<std::uint8_t> region(static_cast<std::size_t>(need));
    wire::TableReport report;
    const wire::Manifest* m = wire::ManifestLoad(region.data(), need, bytes, static_cast<std::int64_t>(size), &report);
    if (m == nullptr || report.damaged || report.refused) return refuse(Code::invalid, "decode_manifest: corrupt data");
    Decoder dec;
    map_manifest(dec, out, *m);
    return dec.ok ? Status{} : refuse(Code::invalid, "decode_manifest: bad field");
}

bool input_for_minor(Message& m, std::uint32_t minor) {
    if (m.kind != MessageKind::input || minor >= 1) return true;
    const bool press = m.input.kind == InputKind::pointer_down || m.input.kind == InputKind::pointer_up;
    if (has_form(m, minor)) return !press || m.input.button == 0;
    if (m.input.kind != InputKind::paste || m.input.text.empty()) return false;
    m.input.kind = InputKind::text;
    m.input.files.clear();
    m.input.image_bytes = 0;
    m.handle.reset();
    return true;
}

Status encode_message(const Message& m, std::size_t max_frame_bytes, std::vector<std::uint8_t>& out, std::uint32_t minor) {
    if (!has_form(m, minor)) return refuse(Code::invalid, std::string("encode_message: interface minor ") + std::to_string(minor) + " has no such " + kind_name(m.kind));
    if (max_frame_bytes == 0 || max_frame_bytes > kMaxFrameBytes) return refuse(Code::invalid, "encode_message: invalid max_frame_bytes");
    WireScratch& sc = wire_scratch();
    wire::PacketBuilder b(sc.allocator());
    wire::Body& body = b.GetRoot()->body;
    Encoder enc{b.main};
    enc.minor = minor;
    switch (m.kind) {
        case MessageKind::hello: body.type = wire::BodyType::Hello; body.hello = {}; map_hello(enc, m.hello, body.hello); break;
        case MessageKind::hello_reply: body.type = wire::BodyType::HelloReply; body.hello_reply = {}; map_hello_reply(enc, m.hello_reply, body.hello_reply); break;
        case MessageKind::ready: body.type = wire::BodyType::Ready; body.ready = {}; map_ready(enc, m.ready, body.ready); break;
        case MessageKind::heartbeat: body.type = wire::BodyType::Heartbeat; body.heartbeat = {}; map_heartbeat(enc, m.heartbeat, body.heartbeat); break;
        case MessageKind::handover: body.type = wire::BodyType::Handover; body.handover = {}; map_handover(enc, m.handover, body.handover); break;
        case MessageKind::channel: body.type = wire::BodyType::Channel; body.channel = {}; map_channel(enc, m.channel, body.channel); break;
        case MessageKind::process_request: body.type = wire::BodyType::ProcessRequest; body.process_request = {}; map_proc_req(enc, m.process_request, body.process_request); break;
        case MessageKind::process_notice: body.type = wire::BodyType::ProcessNotice; body.process_notice = {}; map_proc_notice(enc, m.process_notice, body.process_notice); break;
        case MessageKind::frame_tick: body.type = wire::BodyType::FrameTick; body.frame_tick = {}; map_tick(enc, m.frame_tick, body.frame_tick); break;
        case MessageKind::surface: body.type = wire::BodyType::Surface; body.surface = {}; map_surface(enc, m.surface, body.surface); break;
        case MessageKind::input: body.type = wire::BodyType::Input; body.input = {}; map_input(enc, m.input, body.input); break;
        default: enc.ok = false; break;
    }
    Status st = !enc.ok ? refuse(Code::invalid, "encode_message: invalid field value") : save_packet_table(b, max_frame_bytes, out);
    sc.trim(b);
    return st;
}

Status decode_message(const void* data, std::size_t size, Message& out) {
    std::vector<std::uint8_t> tmp;
    return decode_packet_into(data, size, tmp, out);
}

Session::Session(Role role, Limits limits) : role_(role), limits_(limits) {}
Session::Session(Session&& o) noexcept
    : unsent_(std::move(o.unsent_)), unsent_bytes_(std::exchange(o.unsent_bytes_, 0)), handle_waited_for_(std::exchange(o.handle_waited_for_, false)), handle_since_(o.handle_since_), rx_buf_(std::move(o.rx_buf_)), role_(o.role_), limits_(o.limits_), phase_(o.phase_.load()), has_peer_(o.has_peer_.load()),
      hello_sent_(o.hello_sent_.load()), hello_reply_sent_(o.hello_reply_sent_.load()), refusal_sent_(o.refusal_sent_.load()),
      peer_side_(o.peer_side_.load()), peer_hello_(std::move(o.peer_hello_)), hello_count_(o.hello_count_.load()),
      delivered_count_(o.delivered_count_.load()), minor_(o.minor_.load()), send_buf_(std::move(o.send_buf_)), recv_buf_(std::move(o.recv_buf_)), decode_region_(std::move(o.decode_region_)) {
    o.phase_.store(Phase::closed, std::memory_order_release); o.has_peer_.store(false, std::memory_order_release); o.rx_buf_.clear();
}
Session& Session::operator=(Session&& o) noexcept {
    if (this != &o) {
        unsent_ = std::move(o.unsent_); unsent_bytes_ = std::exchange(o.unsent_bytes_, 0); o.unsent_.clear();
        handle_waited_for_ = std::exchange(o.handle_waited_for_, false); handle_since_ = o.handle_since_;
        rx_buf_ = std::move(o.rx_buf_); role_ = o.role_; limits_ = o.limits_;
        phase_.store(o.phase_.load()); has_peer_.store(o.has_peer_.load());
        hello_sent_.store(o.hello_sent_.load()); hello_reply_sent_.store(o.hello_reply_sent_.load()); refusal_sent_.store(o.refusal_sent_.load());
        peer_side_.store(o.peer_side_.load()); peer_hello_ = std::move(o.peer_hello_);
        hello_count_.store(o.hello_count_.load()); delivered_count_.store(o.delivered_count_.load()); minor_.store(o.minor_.load());
        send_buf_ = std::move(o.send_buf_); recv_buf_ = std::move(o.recv_buf_); decode_region_ = std::move(o.decode_region_);
        o.phase_.store(Phase::closed, std::memory_order_release); o.has_peer_.store(false, std::memory_order_release); o.rx_buf_.clear();
    }
    return *this;
}

Status Session::check_limits() const {
    if (limits_.major == 0) return refuse(Code::invalid, "interface: core major version 0 is invalid");
    if (limits_.max_frame_bytes == 0 || limits_.max_frame_bytes > kMaxFrameBytes) return refuse(Code::invalid, "interface: max_frame_bytes out of bounds");
    if (!valid_rescue_chord(limits_.rescue)) return refuse(Code::invalid, "interface: invalid rescue chord");
    return Status{};
}

Status Session::validate_send(const Message& m) const {
    if (Status s = check_limits(); !s.ok()) return s;
    const Phase cur_phase = phase();
    if (cur_phase == Phase::closed) return refuse(Code::closed, "interface send: session is closed");
    bool req = false, allow = false;
    handle_policy(m, req, allow);
    if (req && !m.handle.valid()) return refuse(Code::invalid, std::string("interface send: ") + kind_name(m.kind) + " needs a handle");
    if (!allow && m.handle.valid()) return refuse(Code::invalid, std::string("interface send: unexpected handle on ") + kind_name(m.kind));
    if (role_ == Role::core && m.kind == MessageKind::hello_reply && !m.hello_reply.accepted) {
        if (refusal_sent_.load(std::memory_order_acquire) || hello_reply_sent_.load(std::memory_order_acquire) ||
            (cur_phase != Phase::awaiting_hello && cur_phase != Phase::refused)) {
            return refuse(Code::invalid, "interface send: unexpected hello refusal");
        }
        return Status{};
    }
    if (cur_phase == Phase::refused) return refuse(Code::invalid, "interface send: session refused");
    if (role_ == Role::application && m.kind == MessageKind::hello) {
        if (cur_phase != Phase::awaiting_hello || hello_sent_.load(std::memory_order_acquire)) return refuse(Code::invalid, "interface send: duplicate hello");
        return Status{};
    }
    if (cur_phase != Phase::accepted && cur_phase != Phase::ready) return refuse(Code::invalid, std::string("interface send: ") + kind_name(m.kind) + " before hello accepted");
    if (role_ == Role::core && m.kind == MessageKind::hello_reply) {
        if (hello_reply_sent_.load(std::memory_order_acquire)) return refuse(Code::invalid, "interface send: duplicate hello_reply after handshake");
        return Status{};
    }
    if (m.kind == MessageKind::input && is_blocked_input(limits_, m.input)) return refuse(Code::invalid, "interface send: rescue chord is never delivered to application window");
    if (!has_peer_.load(std::memory_order_acquire) || !direction_ok(role_, peer_side_.load(std::memory_order_acquire), m.kind)) return refuse(Code::invalid, std::string("interface send: wrong role or side for ") + kind_name(m.kind));
    if (!has_form(m, agreed_minor())) return refuse(Code::invalid, std::string("interface send: the peer speaks minor ") + std::to_string(agreed_minor()) + ", which has no such " + kind_name(m.kind));
    return Status{};
}

Status Session::validate_recv(const Message& m) {
    const Phase cur_phase = phase();
    if (cur_phase == Phase::refused) return refuse(Code::invalid, "interface recv: session already refused");
    auto fail = [&](const Status& s) { phase_.store(Phase::refused, std::memory_order_release); return s; };
    bool req = false, allow = false;
    handle_policy(m, req, allow);
    if ((req && !m.handle.valid()) || (!allow && m.handle.valid())) return fail(refuse(Code::invalid, std::string("interface recv: handle mismatch on ") + kind_name(m.kind)));
    if (cur_phase == Phase::awaiting_hello) {
        if (role_ == Role::core) {
            if (m.kind != MessageKind::hello) return fail(refuse(Code::invalid, std::string("interface recv: received ") + kind_name(m.kind) + " before hello was accepted"));
            if (m.hello.side != Side::server && m.hello.side != Side::window) return fail(refuse(Code::invalid, "interface recv: hello has unknown side"));
            if (Status s = check_version_pair("hello", m.hello.major, m.hello.min_minor, m.hello.minor, limits_.major, limits_.minor); !s.ok()) return fail(s);
            if (Status s = check_state_epochs("hello", m.hello.min_readable_state_epoch, m.hello.current_state_epoch); !s.ok()) return fail(s);
            if (limits_.enforce_target_state_epoch || limits_.target_min_state_epoch > 0 || limits_.target_current_state_epoch > 0) {
                if (Status s = check_state_epoch_compat(m.hello.min_readable_state_epoch, m.hello.current_state_epoch, limits_.target_min_state_epoch, limits_.target_current_state_epoch); !s.ok()) return fail(s);
            }
            peer_side_.store(m.hello.side, std::memory_order_release);
            peer_hello_ = m.hello;
            minor_.store(std::min(m.hello.minor, limits_.minor), std::memory_order_release);
            has_peer_.store(true, std::memory_order_release);
        } else {
            if (m.kind != MessageKind::hello_reply || !hello_sent_.load(std::memory_order_acquire)) return fail(refuse(Code::invalid, std::string("interface recv: expected hello_reply, got ") + kind_name(m.kind)));
            if (Status s = check_hello_reply(peer_hello_, m.hello_reply, limits_.major); !s.ok()) return fail(s);
            minor_.store(std::min(peer_hello_.minor, m.hello_reply.minor), std::memory_order_release);
        }
        phase_.store(Phase::accepted, std::memory_order_release);
        hello_count_.fetch_add(1, std::memory_order_acq_rel);
        return Status{};
    }
    if (m.kind == MessageKind::hello || m.kind == MessageKind::hello_reply) return fail(refuse(Code::invalid, "interface recv: duplicate hello after handshake"));
    if (m.kind == MessageKind::input && is_blocked_input(limits_, m.input)) return fail(refuse(Code::invalid, "interface recv: rescue chord stripped; application window may never receive it"));
    if (!direction_ok(role_ == Role::core ? Role::application : Role::core, peer_side_.load(std::memory_order_acquire), m.kind)) return fail(refuse(Code::invalid, std::string("interface recv: disallowed ") + kind_name(m.kind) + " for peer side"));
    if (!has_form(m, agreed_minor())) return fail(refuse(Code::invalid, std::string("interface recv: minor ") + std::to_string(agreed_minor()) + " has no such " + kind_name(m.kind)));
    if (m.kind == MessageKind::ready) phase_.store(Phase::ready, std::memory_order_release);
    delivered_count_.fetch_add(1, std::memory_order_acq_rel);
    return Status{};
}

Status Session::encode_frame(const Message& message, std::vector<std::uint8_t>& out) const {
    if (Status s = encode_message(message, limits_.max_frame_bytes, out,
                                  message.kind == MessageKind::hello || message.kind == MessageKind::hello_reply ? kInterfaceMinor : agreed_minor()); !s.ok()) return s;
    std::uint8_t header[kHeaderBytes] = {kMagic0, kMagic1, static_cast<std::uint8_t>(message.handle.valid() ? kFlagHandle : 0), 0};
    write_u32(header + 4, static_cast<std::uint32_t>(out.size()));
    out.insert(out.begin(), header, header + kHeaderBytes);
    return Status{};
}

Status Session::fail_transport(const Status& s) {
    phase_.store((s.code == Code::closed) ? Phase::closed : Phase::refused, std::memory_order_release);
    return s;
}

// What a message that went (or is on its way, in order) makes of this end.
void Session::sent(const Message& message) {
    if (role_ == Role::application && message.kind == MessageKind::hello) {
        peer_side_.store(message.hello.side, std::memory_order_release);
        peer_hello_ = message.hello;
        hello_sent_.store(true, std::memory_order_release);
        has_peer_.store(true, std::memory_order_release);
    } else if (role_ == Role::application && message.kind == MessageKind::ready) {
        phase_.store(Phase::ready, std::memory_order_release);
    } else if (role_ == Role::core && message.kind == MessageKind::hello_reply) {
        hello_reply_sent_.store(true, std::memory_order_release);
        if (!message.hello_reply.accepted) refusal_sent_.store(true, std::memory_order_release);
    }
}

Status Session::send(const Handle& connection, const Message& message) {
    if (Status s = validate_send(message); !s.ok()) return s;
    if (Status s = encode_frame(message, send_buf_); !s.ok()) return s;
    const int wait = limits_.io_timeout_ms;
    for (; !unsent_.empty(); unsent_.pop_front()) {
        Unsent& u = unsent_.front();
        if (Status s = write_all_timeout(connection, u.bytes.data() + u.at, u.bytes.size() - u.at, wait); !s.ok()) return fail_transport(s);
        unsent_bytes_ -= u.bytes.size() - u.at;
        u.at = u.bytes.size();
        if (u.handle.valid()) { if (Status s = platform::send_handle_timeout(connection, u.handle.get(), wait); !s.ok()) return fail_transport(s); }
    }
    if (Status s = write_all_timeout(connection, send_buf_.data(), send_buf_.size(), wait); !s.ok()) return fail_transport(s);
    if (message.handle.valid()) { if (Status s = platform::send_handle_timeout(connection, message.handle.get(), wait); !s.ok()) return fail_transport(s); }
    sent(message);
    return Status{};
}

Status Session::post(const Handle& connection, Message message) {
    if (Status s = validate_send(message); !s.ok()) return s;
    Unsent u;
    if (Status s = encode_frame(message, u.bytes); !s.ok()) return s;
    u.handle = std::move(message.handle);
    unsent_bytes_ += u.bytes.size();
    unsent_.push_back(std::move(u));
    if (Status s = flush(connection); !s.ok()) return s;
    sent(message);
    return Status{};
}

Status Session::flush(const Handle& connection) {
    while (!unsent_.empty()) {
        Unsent& u = unsent_.front();
        while (u.at < u.bytes.size()) {
            std::size_t wrote = 0;
            const Status s = platform::write_some_now(connection, u.bytes.data() + u.at, u.bytes.size() - u.at, wrote);
            if (s.code == Code::busy) return Status{};
            if (!s.ok()) return fail_transport(s);
            u.at += wrote;
            unsent_bytes_ -= wrote;
        }
        if (u.handle.valid()) {
#if defined(_WIN32)
            const Status s = platform::send_handle_timeout(connection, u.handle.get(), limits_.io_timeout_ms);
#else
            const Status s = platform::send_handle_timeout(connection, u.handle.get(), 0);
            if (s.code == Code::busy) return Status{};
#endif
            if (!s.ok()) return fail_transport(s);
        }
        unsent_.pop_front();
    }
    return Status{};
}

Status Session::validate_rx_header(std::uint32_t& out_len) {
    const std::uint8_t* h = rx_buf_.data();
    auto fail_ref = [&](Code c, const std::string& w) { phase_.store(Phase::refused, std::memory_order_release); rx_buf_.clear(); return refuse(c, w); };
    if (h[0] != kMagic0 || h[1] != kMagic1 || (h[2] & ~kFlagHandle) != 0 || h[3] != 0) return fail_ref(Code::invalid, "interface recv: corrupt binary frame header");
    out_len = read_u32(h + 4);
    if (out_len == 0) return fail_ref(Code::invalid, "interface recv: zero-length frame");
    if (out_len > limits_.max_frame_bytes) return fail_ref(Code::too_long, "interface recv: frame size " + std::to_string(out_len) + " exceeds limit " + std::to_string(limits_.max_frame_bytes));
    return Status{};
}

Status Session::poll_recv_with_timeout(const Handle& connection, Message& out, bool& ready, int handle_timeout_ms) {
    out = Message{}; ready = false;
    if (Status s = check_limits(); !s.ok()) return s;
    const Phase rp = phase();
    if (rp == Phase::closed) return refuse(Code::closed, "interface recv: session closed");
    if (rp == Phase::refused) return refuse(Code::invalid, "interface recv: session refused");
    Status hs = pump_bytes(connection, rx_buf_, kHeaderBytes, 0, "interface frame header");
    if (hs.code == Code::busy) return Status{};
    if (!hs.ok()) {
        phase_.store((hs.code == Code::closed && hs.what.find(": closed") != std::string::npos) ? Phase::closed : Phase::refused, std::memory_order_release);
        return hs;
    }
    std::uint32_t len = 0;
    if (Status vhs = validate_rx_header(len); !vhs.ok()) return vhs;
    Status bs = pump_bytes(connection, rx_buf_, kHeaderBytes + static_cast<std::size_t>(len), 0, "interface frame body");
    if (bs.code == Code::busy) return Status{};
    if (!bs.ok()) { phase_.store(Phase::refused, std::memory_order_release); return bs; }

    Message decoded;
    const bool has_handle_flag = (rx_buf_[2] & kFlagHandle) != 0;
    auto fail_ref = [&](Code c, const std::string& w) {
        rx_buf_.clear(); if (has_handle_flag) { Handle stray; (void)recv_handle_timeout(connection, stray, 0); stray.reset(); }
        phase_.store(Phase::refused, std::memory_order_release);
        return refuse(c, w);
    };
    if (Status ds = decode_packet_into(rx_buf_.data() + kHeaderBytes, len, decode_region_, decoded); !ds.ok()) return fail_ref(ds.code, ds.what);

    bool h_req = false, h_allow = false;
    handle_policy(decoded, h_req, h_allow);
    if (phase() == Phase::awaiting_hello) {
        if (has_handle_flag || (role_ == Role::core && decoded.kind != MessageKind::hello) || (role_ == Role::application && decoded.kind != MessageKind::hello_reply))
            return fail_ref(Code::invalid, std::string("interface recv: unexpected ") + kind_name(decoded.kind) + (has_handle_flag ? " with handle" : "") + " before handshake");
    } else if (decoded.kind != MessageKind::hello && decoded.kind != MessageKind::hello_reply) {
        const Role sender_role = (role_ == Role::core) ? Role::application : Role::core;
        if (!direction_ok(sender_role, peer_side_.load(std::memory_order_acquire), decoded.kind))
            return fail_ref(Code::invalid, std::string("interface recv: disallowed ") + kind_name(decoded.kind) + " for peer side");
        if ((h_req && !has_handle_flag) || (!h_allow && has_handle_flag))
            return fail_ref(Code::invalid, std::string("interface recv: handle mismatch on ") + kind_name(decoded.kind));
    } else if (has_handle_flag) return fail_ref(Code::invalid, std::string("interface recv: handle mismatch on ") + kind_name(decoded.kind));

    Handle attached;
    if (has_handle_flag) {
        // The frame is whole, and its handle comes behind it: at once, or when a sender that does not wait has room for it.
        // A poll does not wait for it: the frame stays here and the next poll looks again, until as long as a read may
        // take has gone by since the frame was whole. Then it is refused.
#if !defined(_WIN32)
        if (handle_timeout_ms == 0) {
            const Status now = recv_handle_timeout(connection, attached, 0);
            if (now.code == Code::busy) {
                const auto at = std::chrono::steady_clock::now();
                if (!std::exchange(handle_waited_for_, true)) handle_since_ = at;
                if (limits_.io_timeout_ms < 0 || at - handle_since_ < std::chrono::milliseconds(limits_.io_timeout_ms != 0 ? limits_.io_timeout_ms : 1000)) return Status{};
                rx_buf_.clear(); phase_.store(Phase::refused, std::memory_order_release);
                return refuse(Code::busy, "interface recv: the handle of a frame did not come");
            }
            if (!now.ok()) { rx_buf_.clear(); phase_.store(Phase::refused, std::memory_order_release); return now; }
        }
#endif
        // On Windows the handle's id is a write of its own, and a read given no time could take part of it, leaving the
        // rest to be read as the next one ("the message carried no handle"): there even a poll waits.
        const int wait_ms = handle_timeout_ms != 0 ? handle_timeout_ms : (limits_.io_timeout_ms != 0 ? limits_.io_timeout_ms : 1000);
        Status hrs = attached.valid() ? Status{} : recv_handle_timeout(connection, attached, wait_ms);
        if (!hrs.ok()) { rx_buf_.clear(); phase_.store(Phase::refused, std::memory_order_release); return hrs; }
    }
    handle_waited_for_ = false;
    rx_buf_.clear(); decoded.handle = std::move(attached);
    if (Status vs = validate_recv(decoded); !vs.ok()) return vs;
    out = std::move(decoded); ready = true;
    return Status{};
}

Status Session::poll_recv(const Handle& connection, Message& out, bool& ready) {
    return poll_recv_with_timeout(connection, out, ready, 0);
}

Status Session::recv(const Handle& connection, Message& out) {
    out = Message{};
    const int lim_ms = limits_.io_timeout_ms;
    const auto start = std::chrono::steady_clock::now();
    for (;;) {
        const auto el0 = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
        const int h_wait = lim_ms < 0 ? -1 : (lim_ms == 0 ? 0 : static_cast<int>(std::max<std::int64_t>(1, lim_ms - el0)));
        bool ready = false;
        Status s = poll_recv_with_timeout(connection, out, ready, rx_buf_.size() >= kHeaderBytes ? h_wait : 0);
        if (!s.ok() || ready) return s;
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
        if (lim_ms == 0 || (lim_ms > 0 && elapsed >= lim_ms)) {
            phase_.store(Phase::refused, std::memory_order_release);
            return refuse(Code::busy, "interface recv: timed out waiting for complete frame");
        }
        const int wait_ms = lim_ms < 0 ? -1 : static_cast<int>(std::max<std::int64_t>(1, lim_ms - elapsed));
        std::size_t need = kHeaderBytes;
        if (rx_buf_.size() >= kHeaderBytes) {
            std::uint32_t body_len = 0;
            if (Status vhs = validate_rx_header(body_len); !vhs.ok()) return vhs;
            need = kHeaderBytes + static_cast<std::size_t>(body_len);
        }
        if (Status ps = pump_bytes(connection, rx_buf_, need, wait_ms, "interface frame"); !ps.ok()) {
            phase_.store((ps.code == Code::closed && ps.what.find(": closed") != std::string::npos) ? Phase::closed : Phase::refused, std::memory_order_release);
            return ps;
        }
    }
}

Status Session::accept_hello(const Handle& connection, Hello& out_hello) {
    out_hello = Hello{};
    if (role_ != Role::core) return refuse(Code::invalid, "accept_hello: requires core role");
    if (Status s = check_limits(); !s.ok()) return s;
    const Phase ap = phase();
    if (ap == Phase::closed) return refuse(Code::closed, "accept_hello: session closed");
    if (ap != Phase::awaiting_hello) return refuse(Code::invalid, "accept_hello: duplicate hello or session already past handshake");
    Message msg;
    Status s = recv(connection, msg);
    if (!s.ok()) {
        if (phase() == Phase::refused && !refusal_sent_.load(std::memory_order_acquire) && s.code == Code::invalid) {
            Message reply;
            reply.kind = MessageKind::hello_reply;
            reply.hello_reply = {false, limits_.major, limits_.minor, s.what};
            (void)send(connection, reply);
        }
        return s;
    }
    Message reply;
    reply.kind = MessageKind::hello_reply;
    reply.hello_reply = {true, limits_.major, limits_.minor, {}};
    if (Status rs = send(connection, reply); !rs.ok()) return rs;
    out_hello = std::move(msg.hello);
    return Status{};
}

Status Session::client_handshake(const Handle& connection, const Hello& hello, HelloReply* out_reply) {
    if (role_ != Role::application) return refuse(Code::invalid, "client_handshake: requires application role");
    Message req;
    req.kind = MessageKind::hello; req.hello = hello;
    if (Status s = send(connection, req); !s.ok()) return s;
    Message rep;
    if (Status s = recv(connection, rep); !s.ok()) return s;
    if (out_reply != nullptr) *out_reply = rep.hello_reply;
    return Status{};
}

}  // namespace nexus::core::interface
