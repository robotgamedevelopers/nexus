// nexus core, layer 8: portable presenter, surface ring, atomic swap, and rescue chord guard.
#include "window/internal.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <utility>

namespace nexus::core::window {
namespace {

bool is_valid_dim(std::uint32_t w, std::uint32_t h) noexcept {
    return w > 0 && h > 0 && w <= kMaxSurfaceDimension && h <= kMaxSurfaceDimension;
}
bool surface_matches_window(const SurfaceDesc& d, const WindowGeometry& g) noexcept {
    return d.width_px == g.width_px && d.height_px == g.height_px;
}
bool safe_area_changed(const SafeAreaInsets& a, const SafeAreaInsets& b) noexcept {
    return a.top != b.top || a.right != b.right || a.bottom != b.bottom || a.left != b.left;
}
bool layout_geometry_changed(const WindowGeometry& a, const WindowGeometry& b) noexcept {
    return a.width_px != b.width_px || a.height_px != b.height_px || a.scale != b.scale ||
           safe_area_changed(a.safe_area, b.safe_area);
}
std::uint32_t normalize_mods(std::uint32_t m) noexcept { return m & ~interface::mod::caps_lock; }

}  // namespace

const char* backend_name(BackendKind kind) noexcept {
    switch (kind) {
        case BackendKind::headless: return "headless";
        case BackendKind::apple_cocoa: return "apple_cocoa";
        case BackendKind::apple_uikit: return "apple_uikit";
        case BackendKind::linux_wayland: return "linux_wayland";
        case BackendKind::linux_shm: return "linux_shm";
        case BackendKind::win32_dxgi: return "win32_dxgi";
        case BackendKind::win32_gdi: return "win32_gdi";
    }
    return "unknown";
}

Status validate_geometry(const WindowGeometry& geom) noexcept {
    if (!is_valid_dim(geom.width_px, geom.height_px)) return Status{Code::invalid, 0, "window geometry: dimensions out of range"};
    if (!std::isfinite(geom.scale) || geom.scale <= 0.0f || geom.scale > 16.0f) return Status{Code::invalid, 0, "window geometry: invalid display scale"};
    if (!std::isfinite(geom.safe_area.top) || !std::isfinite(geom.safe_area.left) || !std::isfinite(geom.safe_area.bottom) ||
        !std::isfinite(geom.safe_area.right) || geom.safe_area.top < 0.0f || geom.safe_area.left < 0.0f ||
        geom.safe_area.bottom < 0.0f || geom.safe_area.right < 0.0f) {
        return Status{Code::invalid, 0, "window geometry: invalid safe area insets"};
    }
    return Status{};
}

std::uint32_t mac_keycode_for_ascii(char ch) noexcept { return (ch == 'r' || ch == 'R') ? 0x0Fu : 0u; }

bool is_platform_rescue_chord(const WindowEvent& ev, const interface::RescueChord& custom, bool intercept_platform) noexcept {
    if (ev.kind != interface::InputKind::key_down && ev.kind != interface::InputKind::key_up) return false;
    // core.md M12: delegate custom chord matching to the single canonical matcher in interface::is_rescue_chord
    // so window/presenter and interface/Session::send never disagree on extra modifiers or invalid chords.
    interface::Input in{};
    in.kind = ev.kind;
    in.modifiers = ev.modifiers;
    in.key_code = ev.key_code;
    in.key_sym = ev.key_sym;
    if (interface::is_rescue_chord(in, custom)) {
        return true;
    }
    if (!intercept_platform) return false;
    const std::uint32_t mods = normalize_mods(ev.modifiers);
    const std::uint32_t mac_combo = interface::mod::super | interface::mod::control | interface::mod::shift;
    const std::uint32_t pc_combo = interface::mod::alt | interface::mod::control | interface::mod::shift;
    const bool mods_match = ((mods & mac_combo) == mac_combo) || ((mods & pc_combo) == pc_combo);
    return mods_match && (ev.key_sym == 'r' || ev.key_sym == 'R');
}

void to_interface_input(WindowEvent& src, interface::Input& dst) {
    dst.kind = src.kind; dst.modifiers = src.modifiers; dst.key_code = src.key_code; dst.key_sym = src.key_sym;
    dst.repeated = src.repeated; dst.composing = src.composing;
    if (!src.paste_text.empty()) dst.text = std::move(src.paste_text);
    else if (src.text_len > 0) dst.text.assign(src.text, std::min<std::size_t>(src.text_len, kInputTextMaxBytes));
    else dst.text.clear();
    dst.x = src.x; dst.y = src.y; dst.dx = src.dx; dst.dy = src.dy;
    dst.button = src.button; dst.scroll_phase = src.scroll_phase; dst.focused = src.focused;
    dst.width_px = src.width_px; dst.height_px = src.height_px; dst.scale = src.scale;
    dst.clicks = src.clicks; dst.scroll_lines = src.scroll_lines;
    dst.selection_start = src.selection_start; dst.selection_end = src.selection_end;
    dst.files = std::move(src.files); dst.image_bytes = src.image_bytes; dst.read_failed = src.read_failed;
}

Presenter::Presenter(TraceObserver* observer) : observer_(observer) {}
Presenter::~Presenter() { close(); }

Status Presenter::open(const WindowOptions& opts) { return open_with_host(opts, nullptr); }

Status Presenter::open_with_host(const WindowOptions& opts, std::unique_ptr<BackendHost> host) {
    close();
    Status st = validate_geometry(opts.initial);
    if (!st.ok()) return st;
    if (!is_valid_dim(opts.rescue_width_px, opts.rescue_height_px)) return Status{Code::invalid, 0, "window open: invalid rescue dimensions"};
    if (!interface::valid_rescue_chord(opts.interface_rescue)) return Status{Code::invalid, 0, "window open: invalid rescue chord"};
    opts_ = opts; geom_ = opts.initial;
    host_ = host ? std::move(host) : (opts.headless ? make_headless_backend_host() : make_backend_host());
    if (!host_) return Status{Code::os, 0, "window open: backend alloc failed"};
    st = host_->open(opts_, geom_);
    if (!st.ok()) { host_.reset(); return st; }
    st = validate_geometry(geom_);
    if (!st.ok()) { host_->close(); host_.reset(); return st; }

    open_ = true;
    active_owner_ = presented_owner_ = pending_owner_ = pre_rescue_owner_ = 0;
    presented_frame_ = frame_counter_ = commit_seq_ = switch_count_ = rescue_intercept_count_ = 0;
    presented_w_ = presented_h_ = suppressed_code_ = suppressed_sym_ = 0;
    presented_kind_ = interface::SurfaceKind::shm;
    swap_pending_ = rescue_active_ = stretched_ = pending_layout_present_ = blank_on_swap_ = rescue_leaked_ = crash_dropped_ = suppress_rescue_release_ = false;
    ev_head_ = ev_tail_ = ev_count_ = 0; rescue_stream_.owner = kRescueOwner;
    rescue_stream_.alive = true;
    emit(TraceOp::init, 0, geom_.width_px, geom_.height_px, false);
    return Status{};
}

void Presenter::close() {
    for (std::size_t i = 0; i < 2; ++i) release_stream(streams_[i]);
    release_stream(rescue_stream_);
    if (host_) { host_->close(); host_.reset(); }
    open_ = false;
    events_ = {};
    ev_head_ = ev_tail_ = ev_count_ = 0;
    active_owner_ = presented_owner_ = pending_owner_ = pre_rescue_owner_ = 0;
    rescue_active_ = swap_pending_ = stretched_ = pending_layout_present_ = false;
}

BackendKind Presenter::backend() const noexcept { return host_ ? host_->kind() : BackendKind::headless; }
bool Presenter::has_native_display() const noexcept { return host_ && host_->has_native_display(); }
bool Presenter::wants_frames() const noexcept { return host_ && host_->wants_frames(); }
void Presenter::configure_overlay(const OverlaySettings& settings) { if (host_) host_->configure_overlay(settings); }
void Presenter::hide_overlay(bool hand_off) { if (host_) host_->hide_overlay(hand_off); }
void Presenter::show_overlay() { if (host_) host_->show_overlay(); }
void Presenter::set_there(bool there) { if (host_) host_->set_there(there); }
bool Presenter::take_reopened() { return host_ && host_->take_reopened(); }
bool Presenter::take_quit_asked() { return host_ && host_->take_quit_asked(); }
void Presenter::on_terminate(std::function<void()> prepare) { if (host_) host_->on_terminate(std::move(prepare)); }
bool Presenter::take_overlay_notice(OverlayNotice& out) { return host_ && host_->take_overlay_notice(out); }
bool Presenter::native_close_requested() const noexcept { return host_ && host_->native_close_requested(); }

PresenterSnapshot Presenter::snapshot() const noexcept {
    return {active_owner_, presented_owner_, pending_owner_, presented_frame_, presented_w_, presented_h_,
            presented_kind_, swap_pending_, rescue_active_, stretched_, blank_on_swap_, rescue_leaked_,
            crash_dropped_, switch_count_, rescue_intercept_count_};
}

Presenter::OwnerStream* Presenter::find_stream(OwnerId owner) noexcept {
    if (owner == kRescueOwner) return &rescue_stream_;
    for (std::size_t i = 0; i < 2; ++i) if (streams_[i].owner == owner && streams_[i].owner != 0) return &streams_[i];
    return nullptr;
}
const Presenter::OwnerStream* Presenter::find_stream_const(OwnerId owner) const noexcept {
    if (owner == kRescueOwner) return &rescue_stream_;
    for (std::size_t i = 0; i < 2; ++i) if (streams_[i].owner == owner && streams_[i].owner != 0) return &streams_[i];
    return nullptr;
}
Presenter::OwnerStream* Presenter::alloc_stream(OwnerId owner) {
    if (owner == kRescueOwner) return &rescue_stream_;
    if (auto* e = find_stream(owner)) { e->alive = true; return e; }
    for (std::size_t i = 0; i < 2; ++i) if (streams_[i].owner == 0) { streams_[i].owner = owner; streams_[i].alive = true; return &streams_[i]; }
    for (int pass = 0; pass < 2; ++pass) {
        for (std::size_t i = 0; i < 2; ++i) {
            if (streams_[i].owner != presented_owner_ && streams_[i].owner != active_owner_ && streams_[i].owner != pre_rescue_owner_ && (pass == 1 || !streams_[i].alive)) {
                release_stream(streams_[i]);
                streams_[i].owner = owner; streams_[i].alive = true;
                return &streams_[i];
            }
        }
    }
    return nullptr;
}

void Presenter::release_stream(OwnerStream& stream) noexcept {
    stream.owner = 0; stream.alive = false; stream.has_ready_surface = false;
    stream.latest_ready_seq = 0; stream.ready_idx = -1; stream.presented_idx = -1;
    for (std::size_t i = 0; i < kSurfaceRingCapacity; ++i) {
        stream.ring[i].state = SlotState::free;
        stream.ring[i].commit_seq = 0;
        stream.ring[i].backing.reset();
    }
}

void Presenter::demote_presented(OwnerStream& stream) noexcept {
    if (stream.presented_idx >= 0) {
        if (stream.ready_idx < 0) {
            stream.ring[stream.presented_idx].state = SlotState::ready;
            stream.ready_idx = stream.presented_idx;
        } else {
            stream.ring[stream.presented_idx].state = SlotState::free;
        }
        stream.presented_idx = -1;
    }
}

Status Presenter::activate_initial(OwnerId owner) {
    if (!open_) return Status{Code::closed, 0, "activate_initial: window not open"};
    if (owner == kRescueOwner) return Status{Code::invalid, 0, "activate_initial: owner must be non-zero"};
    OwnerStream* st = alloc_stream(owner);
    if (!st) return Status{Code::busy, 0, "activate_initial: no free owner stream"};
    st->alive = true;
    if (active_owner_ == 0) active_owner_ = owner;
    return Status{};
}

Status Presenter::set_geometry(const WindowGeometry& geom) {
    if (!open_) return Status{Code::closed, 0, "set_geometry: window not open"};
    Status st = validate_geometry(geom);
    if (!st.ok()) return st;
    const bool layout_changed = layout_geometry_changed(geom, geom_);
    bool next_stretched = stretched_;
    bool presented = false;
    if (presented_owner_ != 0) {
        const OwnerStream* ps = find_stream_const(presented_owner_);
        if (ps && ps->presented_idx >= 0) {
            const auto& slot = ps->ring[ps->presented_idx];
            next_stretched = (presented_owner_ != kRescueOwner) && !surface_matches_window(slot.desc, geom);
            Status pst = host_->present_surface(slot.backing.get(), slot.desc, geom, next_stretched);
            if (!pst.ok()) return pst;
            presented = true;
        }
    }
    geom_ = geom; stretched_ = next_stretched;
    pending_layout_present_ = !presented && (pending_layout_present_ || layout_changed);
    if (layout_changed) {
        WindowEvent ev{}; ev.kind = interface::InputKind::resize;
        ev.width_px = geom_.width_px; ev.height_px = geom_.height_px; ev.scale = geom_.scale; ev.focused = geom_.focused;
        enqueue_event(ev);
    }
    emit(TraceOp::resize, presented_owner_, geom_.width_px, geom_.height_px, stretched_);
    return Status{};
}

Status Presenter::write_stream_slot(OwnerStream& stream, const SurfaceDesc& desc, const std::uint8_t* rgba_pixels,
                                    platform::Handle native_handle) {
    if (!is_valid_dim(desc.width_px, desc.height_px)) return Status{Code::invalid, 0, "submit_surface: bad dimensions"};
    const std::uint32_t row = desc.width_px * bytes_per_pixel(desc.format);
    const std::uint32_t stride = desc.stride != 0 ? desc.stride : row;
    if (stride < row) return Status{Code::invalid, 0, "submit_surface: stride too small"};
    if (!rgba_pixels && !native_handle.valid()) return Status{Code::invalid, 0, "submit_surface: null pixels and handle"};

    int chosen = -1;
    for (int i = 0; i < static_cast<int>(kSurfaceRingCapacity); ++i) {
        if (i != stream.presented_idx && stream.ring[i].state == SlotState::free) { chosen = i; break; }
    }
    if (chosen < 0) {
        std::uint64_t oldest = UINT64_MAX;
        for (int i = 0; i < static_cast<int>(kSurfaceRingCapacity); ++i) {
            if (i != stream.presented_idx && stream.ring[i].commit_seq < oldest) {
                oldest = stream.ring[i].commit_seq; chosen = i;
            }
        }
    }
    if (chosen < 0) return Status{Code::busy, 0, "submit_surface: ring busy"};

    SurfaceDesc norm = desc; norm.stride = stride;
    RingSlot& slot = stream.ring[chosen];
    Status st = host_->upload_surface(slot.backing, norm, rgba_pixels, std::move(native_handle));
    if (!st.ok()) return st;
    if (stream.ready_idx >= 0 && stream.ready_idx != chosen && stream.ready_idx != stream.presented_idx) {
        stream.ring[stream.ready_idx].state = SlotState::free;
    }
    slot.desc = norm; slot.commit_seq = ++commit_seq_; slot.state = SlotState::ready;
    stream.has_ready_surface = true; stream.latest_ready_seq = slot.commit_seq; stream.ready_idx = chosen;
    return Status{};
}

Status Presenter::commit_stream_slot(OwnerStream& stream, bool& out_stretched) {
    const int target_idx = stream.ready_idx >= 0 ? stream.ready_idx : stream.presented_idx;
    if (target_idx < 0) return Status{Code::not_found, 0, "commit_frame: owner has no surface"};
    RingSlot& next_slot = stream.ring[target_idx];
    const bool want_stretch = !surface_matches_window(next_slot.desc, geom_);
    Status st = host_->present_surface(next_slot.backing.get(), next_slot.desc, geom_, want_stretch);
    if (!st.ok()) return st;
    pending_layout_present_ = false;
    if (stream.presented_idx >= 0 && stream.presented_idx != target_idx && stream.ring[stream.presented_idx].state == SlotState::presented) {
        stream.ring[stream.presented_idx].state = SlotState::free;
    }
    next_slot.state = SlotState::presented; stream.presented_idx = target_idx; stream.ready_idx = -1;
    presented_frame_ = next_slot.desc.frame_number; presented_w_ = next_slot.desc.width_px;
    presented_h_ = next_slot.desc.height_px; presented_kind_ = next_slot.desc.kind;
    out_stretched = (stream.owner != kRescueOwner) && want_stretch;
    // A frame of another size is one from before the window was given its place on the screen.
    if (!out_stretched) host_->frame_shown(stream.owner == kRescueOwner ? Overlay::kAnyTick : next_slot.desc.answers_tick);
    return Status{};
}

Status Presenter::switch_presented_stream(OwnerStream& next, OwnerId next_owner) {
    Status st = commit_stream_slot(next, stretched_);
    if (!st.ok()) return st;
    if (presented_owner_ != 0 && presented_owner_ != next_owner) {
        if (OwnerStream* prev = find_stream(presented_owner_)) demote_presented(*prev);
    }
    active_owner_ = presented_owner_ = next_owner;
    return Status{};
}

Status Presenter::refresh_presented_stream(OwnerStream& cur, bool switch_owner) {
    if (cur.ready_idx >= 0) return switch_owner ? switch_presented_stream(cur, cur.owner) : commit_stream_slot(cur, stretched_);
    if (cur.presented_idx >= 0) {
        const auto& slot = cur.ring[cur.presented_idx];
        const bool want_stretch = !surface_matches_window(slot.desc, geom_);
        if (want_stretch != stretched_ || pending_layout_present_) {
            Status hst = host_->present_surface(slot.backing.get(), slot.desc, geom_, want_stretch);
            if (!hst.ok()) return hst;
            stretched_ = want_stretch; pending_layout_present_ = false;
        }
    }
    return Status{};
}

Status Presenter::submit_surface(OwnerId owner, const SurfaceDesc& desc, const std::uint8_t* rgba_pixels, platform::Handle native_handle) {
    if (!open_) return Status{Code::closed, 0, "submit_surface: window not open"};
    if (owner == kRescueOwner) return Status{Code::invalid, 0, "submit_surface: reserved rescue owner"};
    OwnerStream* st = alloc_stream(owner);
    if (!st) return Status{Code::busy, 0, "submit_surface: stream limit reached"};
    st->alive = true;
    Status wst = write_stream_slot(*st, desc, rgba_pixels, std::move(native_handle));
    if (!wst.ok()) return wst;
    emit(TraceOp::submit_surface, owner, desc.width_px, desc.height_px, true);
    return Status{};
}

Status Presenter::submit_rescue_rgba(std::uint32_t width_px, std::uint32_t height_px, std::uint32_t stride_bytes, const std::uint8_t* rgba_pixels) {
    if (!open_) return Status{Code::closed, 0, "submit_rescue_rgba: window not open"};
    if (!rgba_pixels) return Status{Code::invalid, 0, "submit_rescue_rgba: null pixel pointer"};
    SurfaceDesc d{frame_counter_ + 1, width_px, height_px, geom_.scale, interface::SurfaceKind::shm, stride_bytes, PixelFormat::rgba8};
    rescue_stream_.owner = kRescueOwner; rescue_stream_.alive = true;
    return write_stream_slot(rescue_stream_, d, rgba_pixels, {});
}

Status Presenter::request_swap(OwnerId candidate) {
    if (!open_) return Status{Code::closed, 0, "request_swap: window not open"};
    if (candidate == kRescueOwner) return Status{Code::invalid, 0, "request_swap: invalid candidate"};
    OwnerStream* st = alloc_stream(candidate);
    if (!st) return Status{Code::busy, 0, "request_swap: no stream for candidate"};
    pending_owner_ = candidate; swap_pending_ = true;
    emit(TraceOp::request_swap, candidate, geom_.width_px, geom_.height_px, false);
    return Status{};
}

Status Presenter::rollback_to(OwnerId fallback_owner) {
    if (!open_) return Status{Code::closed, 0, "rollback_to: window not open"};
    OwnerStream* fb = find_stream(fallback_owner);
    if (!fb || !fb->has_ready_surface) return Status{Code::not_found, 0, "rollback_to: fallback has no surface"};
    Status st = switch_presented_stream(*fb, fallback_owner);
    if (!st.ok()) return st;
    rescue_active_ = swap_pending_ = false; pending_owner_ = 0; pre_rescue_owner_ = 0;
    ++switch_count_;
    emit(TraceOp::rollback_owner, fallback_owner, presented_w_, presented_h_, stretched_);
    return Status{};
}

Status Presenter::notify_owner_fault(OwnerId owner, bool enter_rescue_if_unbacked) {
    if (!open_) return Status{Code::closed, 0, "notify_owner_fault: window not open"};
    if (OwnerStream* st = find_stream(owner)) st->alive = false;
    if (pending_owner_ == owner) { swap_pending_ = false; pending_owner_ = 0; }
    if (fault_crash_drop_ && owner == presented_owner_) {
        if (auto* prev = find_stream(presented_owner_)) demote_presented(*prev);
        presented_owner_ = presented_w_ = presented_h_ = 0; crash_dropped_ = true;
        host_->clear_surface();
    } else if (enter_rescue_if_unbacked && presented_owner_ == 0 && !rescue_active_) {
        Status rst = enter_rescue_impl(false);
        if (!rst.ok()) return rst;
    }
    emit(TraceOp::owner_crash, owner, presented_w_, presented_h_, crash_dropped_);
    return Status{};
}

Status Presenter::enter_rescue_impl(bool emit_trace) {
    if (!open_) return Status{Code::closed, 0, "enter_rescue: window not open"};
    if (!rescue_stream_.has_ready_surface && rescue_stream_.presented_idx < 0) {
        std::array<std::uint8_t, 4 * 16 * 16> fallback{};
        for (std::size_t i = 0; i < fallback.size(); i += 4) {
            fallback[i + 0] = 0x16u; fallback[i + 1] = 0x18u; fallback[i + 2] = 0x1Du; fallback[i + 3] = 0xFFu;
        }
        Status sst = submit_rescue_rgba(16u, 16u, 64u, fallback.data());
        if (!sst.ok()) return sst;
    }
    const OwnerId prior_owner = rescue_active_ ? pre_rescue_owner_
        : ((presented_owner_ != 0 && presented_owner_ != kRescueOwner) ? presented_owner_
            : (active_owner_ != kRescueOwner ? active_owner_ : 0));
    Status st = switch_presented_stream(rescue_stream_, kRescueOwner);
    if (!st.ok()) return st;
    pre_rescue_owner_ = prior_owner; rescue_active_ = true;
    if (emit_trace) emit(TraceOp::commit_frame, kRescueOwner, presented_w_, presented_h_, true);
    return Status{};
}

Status Presenter::sync_supervisor(const supervisor::StatusSnapshot& snap) {
    if (!open_) return Status{Code::closed, 0, "sync_supervisor: window not open"};
    for (std::size_t i = 0; i < 2; ++i) {
        const OwnerId own = streams_[i].owner;
        if (own != 0 && streams_[i].alive && own != snap.last_good_pair && own != snap.candidate_pair) {
            if (Status fs = notify_owner_fault(own, false); !fs.ok()) return fs;
        }
    }
    if (snap.phase == supervisor::Phase::rescue) return rescue_active_ ? Status{} : enter_rescue();
    if (snap.active_pair == 0) return Status{};
    if (rescue_active_) { pre_rescue_owner_ = snap.active_pair; return Status{}; }
    if (presented_owner_ == 0 && active_owner_ == 0) return activate_initial(snap.active_pair);
    if (presented_owner_ != 0 && presented_owner_ != snap.active_pair) {
        if (snap.active_slot == supervisor::ActiveSlot::last_good && snap.candidate_pair == 0) {
            if (OwnerStream* fb = find_stream(snap.active_pair); fb && fb->has_ready_surface) return rollback_to(snap.active_pair);
        }
        if (pending_owner_ != snap.active_pair) return request_swap(snap.active_pair);
    }
    return Status{};
}

Status Presenter::enter_rescue() { return enter_rescue_impl(true); }

Status Presenter::exit_rescue_impl(OwnerId recovered_owner, bool emit_trace) {
    if (!open_) return Status{Code::closed, 0, "exit_rescue: window not open"};
    if (recovered_owner == kRescueOwner) return Status{Code::invalid, 0, "exit_rescue: owner must be non-zero"};
    OwnerStream* st = find_stream(recovered_owner);
    if (!st || !st->has_ready_surface) return Status{Code::not_found, 0, "exit_rescue: owner has no ready surface"};
    Status pst = switch_presented_stream(*st, recovered_owner);
    if (!pst.ok()) return pst;
    rescue_active_ = swap_pending_ = false; pending_owner_ = 0; pre_rescue_owner_ = 0;
    if (emit_trace) emit(TraceOp::exit_rescue, recovered_owner, presented_w_, presented_h_, stretched_);
    return Status{};
}

Status Presenter::exit_rescue(OwnerId recovered_owner) { return exit_rescue_impl(recovered_owner, true); }

Status Presenter::tick_frame(interface::FrameTick& out_tick) {
    if (!open_) return Status{Code::closed, 0, "tick_frame: window not open"};
    ++frame_counter_;
    host_->tick_begins(frame_counter_);

    std::array<WindowEvent, 64> polled{};
    std::size_t n_polled = 0;
    WindowGeometry pg = geom_;
    Status pst = host_->poll_events(polled.data(), polled.size(), n_polled, pg);
    if (!pst.ok()) return pst;
    if (validate_geometry(pg).ok()) {
        geom_.headroom = pg.headroom; geom_.potential_headroom = pg.potential_headroom; geom_.notch = pg.notch;
        const bool layout_changed = layout_geometry_changed(pg, geom_);
        const bool focus_changed = pg.focused != geom_.focused;
        if (layout_changed || focus_changed) {
            geom_ = pg;
            if (layout_changed) {
                pending_layout_present_ = true;
                WindowEvent rev{}; rev.kind = interface::InputKind::resize;
                rev.width_px = geom_.width_px; rev.height_px = geom_.height_px; rev.scale = geom_.scale; rev.focused = geom_.focused;
                enqueue_event(rev);
            }
            // Cocoa reports its key-window state in the geometry sampled by poll_events.
            // Other backends can supply focus events directly through poll_events.
            if (focus_changed && backend() == BackendKind::apple_cocoa) {
                WindowEvent focus{};
                focus.kind = interface::InputKind::focus;
                focus.focused = geom_.focused;
                enqueue_event(focus);
            }
        }
    }
    for (std::size_t i = 0; i < n_polled; ++i) enqueue_event(std::move(polled[i]));

    if (rescue_active_) {
        if (rescue_stream_.has_ready_surface || rescue_stream_.presented_idx >= 0) {
            Status cst = switch_presented_stream(rescue_stream_, kRescueOwner);
            if (!cst.ok()) return cst;
        } else {
            active_owner_ = presented_owner_ = kRescueOwner;
        }
    } else if (swap_pending_) {
        OwnerStream* cand = find_stream(pending_owner_);
        if (fault_blank_swap_) {
            if (auto* prev = find_stream(presented_owner_)) demote_presented(*prev);
            active_owner_ = pending_owner_; presented_owner_ = presented_w_ = presented_h_ = 0;
            swap_pending_ = false; pending_owner_ = 0; blank_on_swap_ = true;
            host_->clear_surface();
        } else if (cand && cand->alive && cand->has_ready_surface && (cand->ready_idx >= 0 || cand->presented_idx >= 0)) {
            Status cst = switch_presented_stream(*cand, cand->owner);
            if (!cst.ok()) return cst;
            pending_owner_ = 0; swap_pending_ = false; ++switch_count_;
        } else if (OwnerStream* cur = find_stream(presented_owner_)) {
            Status cst = refresh_presented_stream(*cur, false);
            if (!cst.ok()) return cst;
        }
    } else if (OwnerStream* cur = find_stream(presented_owner_ != 0 ? presented_owner_ : active_owner_)) {
        Status cst = refresh_presented_stream(*cur, true);
        if (!cst.ok()) return cst;
    }

    out_tick = {frame_counter_, geom_.width_px, geom_.height_px,
                static_cast<float>(geom_.width_px) / geom_.scale, static_cast<float>(geom_.height_px) / geom_.scale, geom_.scale,
                0, geom_.headroom, geom_.potential_headroom, geom_.notch.left, geom_.notch.top, geom_.notch.right, geom_.notch.bottom};
    emit(TraceOp::commit_frame, presented_owner_, presented_w_, presented_h_, stretched_);
    return Status{};
}

Status Presenter::frame_unchanged(OwnerId owner, std::uint64_t tick) {
    if (!open_) return Status{Code::closed, 0, "frame_unchanged: window not open"};
    OwnerStream* st = find_stream(owner);
    if (!st) return Status{Code::not_found, 0, "frame_unchanged: owner has no surface"};
    if (st->ready_idx >= 0) {
        st->ring[st->ready_idx].desc.answers_tick = tick;  // still to be shown, and said to be then
    } else if (st->presented_idx >= 0) {
        SurfaceDesc& shown = st->ring[st->presented_idx].desc;
        shown.answers_tick = tick;
        if (presented_owner_ == owner && surface_matches_window(shown, geom_)) host_->frame_shown(tick);
    }
    return Status{};
}

Status Presenter::wait(const std::vector<platform::native_handle>& connections, FrameWake& out) {
    out = FrameWake{};
    if (!open_) return Status{Code::closed, 0, "wait: window not open"};
    return host_->wait(connections, out);
}

void Presenter::unwatch() noexcept {
    if (host_) host_->unwatch();
}

void Presenter::enqueue_event(WindowEvent ev) noexcept {
    if (ev_count_ == kInputQueueCapacity) { ev_head_ = (ev_head_ + 1) % kInputQueueCapacity; --ev_count_; }
    events_[ev_tail_] = std::move(ev); ev_tail_ = (ev_tail_ + 1) % kInputQueueCapacity; ++ev_count_;
}

Status Presenter::inject_event(const WindowEvent& ev) {
    if (!open_) return Status{Code::closed, 0, "inject_event: window not open"};
    enqueue_event(ev);
    return Status{};
}

bool Presenter::pop_input(interface::Message& scratch_msg, OwnerId& out_target, bool& out_is_rescue_toggle) {
    out_target = kRescueOwner; out_is_rescue_toggle = false;
    while (ev_count_ > 0) {
        WindowEvent ev = std::exchange(events_[ev_head_], WindowEvent{});
        ev_head_ = (ev_head_ + 1) % kInputQueueCapacity;
        --ev_count_;
        // The rescue terminal has no bracketed-paste handling for clipboard text.
        const bool clipboard = ev.kind == interface::InputKind::paste || ev.kind == interface::InputKind::drop;
        if ((clipboard || !ev.paste_text.empty()) && (rescue_active_ || active_owner_ == kRescueOwner)) continue;
        if (is_platform_rescue_chord(ev, opts_.interface_rescue, opts_.intercept_platform_rescue)) {
            if (fault_leak_rescue_) {
                rescue_leaked_ = true; scratch_msg.kind = interface::MessageKind::input;
                to_interface_input(ev, scratch_msg.input); out_target = active_owner_;
                emit(TraceOp::input_event, active_owner_, 0, 0, true);
                return true;
            }
            if (ev.kind == interface::InputKind::key_down) {
                suppress_rescue_release_ = true; suppressed_code_ = ev.key_code; suppressed_sym_ = ev.key_sym;
                if (ev.repeated) continue;
                ++rescue_intercept_count_;
                if (!rescue_active_) {
                    if (!enter_rescue_impl(false).ok()) {
                        emit(TraceOp::input_event, active_owner_, 0, 0, true);
                        continue;
                    }
                    out_is_rescue_toggle = true;
                    emit(TraceOp::input_event, kRescueOwner, 0, 0, true);
                    return false;
                }
                if (presented_owner_ == kRescueOwner && pre_rescue_owner_ != 0) {
                    OwnerStream* back = find_stream(pre_rescue_owner_);
                    if (back && back->alive && back->has_ready_surface && (back->ready_idx >= 0 || back->presented_idx >= 0)) {
                        const OwnerId target_owner = back->owner;
                        if (exit_rescue_impl(target_owner, false).ok()) {
                            out_is_rescue_toggle = true;
                            emit(TraceOp::input_event, target_owner, 0, 0, true);
                            return false;
                        }
                    }
                }
                emit(TraceOp::input_event, rescue_active_ ? kRescueOwner : active_owner_, 0, 0, true);
                // Nothing to go back to: the view stays, and is told all the same (one that shows a start gets its shell).
                out_is_rescue_toggle = true;
                return false;
            }
            if (ev.kind == interface::InputKind::key_up) suppress_rescue_release_ = false;
            continue;
        }
        if (suppress_rescue_release_) {
            if ((ev.kind == interface::InputKind::key_up &&
                 ((suppressed_code_ != 0 && ev.key_code == suppressed_code_) || (suppressed_sym_ != 0 && ev.key_sym == suppressed_sym_))) ||
                (ev.kind == interface::InputKind::text && ev.text_len == 1 && (ev.text[0] == 'r' || ev.text[0] == 'R'))) {
                if (ev.kind == interface::InputKind::key_up) suppress_rescue_release_ = false;
                continue;
            }
            if (ev.kind == interface::InputKind::key_down) suppress_rescue_release_ = false;
        }
        scratch_msg.kind = interface::MessageKind::input;
        scratch_msg.handle = ev.image ? std::move(*ev.image) : platform::Handle{};
        to_interface_input(ev, scratch_msg.input);
        out_target = rescue_active_ ? kRescueOwner : active_owner_;
        emit(TraceOp::input_event, out_target, 0, 0, false);
        return true;
    }
    return false;
}

Status Presenter::readback_presented(std::uint32_t& out_w, std::uint32_t& out_h, std::vector<std::uint8_t>& out_rgba) {
    if (!open_) return Status{Code::closed, 0, "readback_presented: window not open"};
    const OwnerStream* ps = find_stream_const(presented_owner_);
    if (!ps || ps->presented_idx < 0) return Status{Code::not_found, 0, "readback_presented: nothing presented"};
    const RingSlot& slot = ps->ring[ps->presented_idx];
    return host_->readback(slot.backing.get(), slot.desc, out_w, out_h, out_rgba);
}

void Presenter::emit(TraceOp op, OwnerId owner, std::uint32_t w, std::uint32_t h, bool flag) {
    if (!observer_) return;
    TraceEvent te{op, owner, w, h, flag, snapshot()};
    observer_->on_trace(te);
}

}  // namespace nexus::core::window
