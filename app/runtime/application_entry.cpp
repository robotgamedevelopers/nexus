// nexus application, layer A1: dynamic library entry points backing app server and app window.
#include "app/runtime/abi.h"
#include "app/runtime/loader.h"
#include "app/runtime/runtime.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <limits>
#include <thread>
#include <vector>
#if !defined(_WIN32)
#include <errno.h>
#include <poll.h>
#endif

#ifndef NEXUS_APP_VERSION_STR
#  define NEXUS_APP_VERSION_STR "1.0.17"
#endif

namespace {

using nexus::app::runtime::AppHandler;
using nexus::app::runtime::AppHost;
using nexus::app::runtime::AppPhase;
using nexus::app::runtime::HostConfig;
using nexus::core::interface::Channel;
using nexus::core::interface::ChannelOp;
using nexus::core::interface::FrameTick;
using nexus::core::interface::Heartbeat;
using nexus::core::interface::Side;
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

void write_error(NexusAppRunOptions* options, const std::string& msg) {
    if (options == nullptr) return;
    const std::size_t cap = sizeof(options->error_buf) - 1;
    const std::size_t n = std::min(cap, msg.size());
    if (n > 0) std::memcpy(options->error_buf, msg.data(), n);
    options->error_buf[n] = '\0';
}

class DefaultRuntimeHandler final : public AppHandler {
public:
    DefaultRuntimeHandler(AppHost& host, const Handle& conn) : host_(host), conn_(conn) {}

    Status on_handover(std::uint64_t generation, const std::vector<std::uint8_t>& payload) override {
        last_generation_ = generation;
        last_handover_ = payload;
        return Status{};
    }

    Status on_heartbeat(const Heartbeat& beat) override {
        return host_.send_heartbeat(conn_, beat.round);
    }

    Status on_frame_tick(const FrameTick& tick) override {
        return host_.send_heartbeat(conn_, tick.frame_number);
    }

    Status on_channel(const Channel& ch) override {
        if (ch.name == "echo" && ch.op == ChannelOp::data) {
            Channel reply;
            reply.op = ChannelOp::data;
            reply.id = ch.id;
            reply.name = ch.name;
            reply.payload = ch.payload;
            return host_.send_channel(conn_, reply);
        }
        if (ch.name == "nexus.runtime.drain" && ch.op == ChannelOp::data) {
            if (Status ds = host_.begin_drain(); !ds.ok()) return ds;
            if (Status fs = host_.flush_channels(conn_); !fs.ok()) return fs;
            const std::vector<std::uint8_t>& out_payload = !ch.payload.empty() ? ch.payload : last_handover_;
            return host_.emit_handover(conn_, last_generation_ + 1, out_payload);
        }
        return Status{};
    }

private:
    AppHost& host_;
    const Handle& conn_;
    std::uint64_t last_generation_ = 0;
    std::vector<std::uint8_t> last_handover_;
};

int run_side(Side side, NexusAppRunOptions* options) {
    if (options == nullptr) return static_cast<int>(Code::invalid);
    options->error_buf[0] = '\0';
    if (options->struct_size < sizeof(NexusAppRunOptions)) {
        write_error(options, "nexus_app_run: invalid options struct_size");
        return static_cast<int>(Code::invalid);
    }
    if (options->abi_version != NEXUS_APP_ABI_VERSION) {
        write_error(options, "nexus_app_run: abi version mismatch");
        return static_cast<int>(Code::invalid);
    }
    if (options->connection_handle == nexus::core::platform::invalid_handle) {
        write_error(options, "nexus_app_run: invalid connection handle");
        return static_cast<int>(Code::invalid);
    }

    HostConfig cfg;
    cfg.side = side;
    if (Status ms = nexus::app::runtime::manifest_from_c(nexus_app_manifest(), cfg.manifest); !ms.ok()) {
        write_error(options, ms.what);
        return static_cast<int>(ms.code);
    }
    cfg.require_handover = (options->flags & NEXUS_APP_FLAG_EXPECT_HANDOVER) != 0u;
    cfg.expected_held = options->expected_held;
    cfg.heartbeat_timeout_ms = options->heartbeat_timeout_ms;

    BorrowedHandle borrowed(options->connection_handle);
    AppHost host(cfg);
    DefaultRuntimeHandler handler(host, borrowed.handle);

    if (Status s = host.handshake(borrowed.handle); !s.ok()) {
        write_error(options, s.what);
        return static_cast<int>(s.code);
    }
    constexpr std::uint64_t kMaxAdoptBudgetMs = std::uint64_t{365} * 86400ULL * 1000ULL;
    const std::uint64_t raw_budget_ms = cfg.heartbeat_timeout_ms > 0 ? cfg.heartbeat_timeout_ms : 15000u;
    const std::uint64_t adopt_budget_ms = std::min(raw_budget_ms, kMaxAdoptBudgetMs);
    const auto adopt_deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(static_cast<std::int64_t>(adopt_budget_ms));
    while (!host.can_mark_ready()) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= adopt_deadline) {
            write_error(options, "nexus_app_run: pre-ready adoption deadline exceeded");
            return static_cast<int>(Code::closed);
        }
        bool received = false;
        if (Status s = host.poll_recv_once(borrowed.handle, handler, received); !s.ok()) {
            if (std::chrono::steady_clock::now() >= adopt_deadline) {
                write_error(options, "nexus_app_run: pre-ready adoption deadline exceeded");
                return static_cast<int>(Code::closed);
            }
            write_error(options, s.what);
            return static_cast<int>(s.code);
        }
        if (received) continue;

        const auto after_poll = std::chrono::steady_clock::now();
        if (after_poll >= adopt_deadline) {
            write_error(options, "nexus_app_run: pre-ready adoption deadline exceeded");
            return static_cast<int>(Code::closed);
        }
#if !defined(_WIN32)
        const auto rem_count =
            std::chrono::duration_cast<std::chrono::milliseconds>(adopt_deadline - after_poll).count() + 1;
        const int poll_ms = static_cast<int>(
            std::min<std::int64_t>(rem_count, static_cast<std::int64_t>(std::numeric_limits<int>::max())));
        struct pollfd pfd {};
        pfd.fd = static_cast<int>(borrowed.handle.get());
        pfd.events = POLLIN;
        const int rc = ::poll(&pfd, 1, poll_ms);
        if (rc < 0 && errno != EINTR) {
            write_error(options, "nexus_app_run: poll failed during pre-ready adoption");
            return static_cast<int>(Code::os);
        }
#else
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
#endif
    }
    const char* ready_detail = side == Side::server ? "app-server-ready" : "app-window-ready";
    if (Status s = host.mark_ready(borrowed.handle, ready_detail); !s.ok()) {
        write_error(options, s.what);
        return static_cast<int>(s.code);
    }
    while (host.phase() == AppPhase::ready || host.phase() == AppPhase::draining) {
        Status s = host.recv_once(borrowed.handle, handler);
        if (!s.ok()) {
            if (s.code == Code::closed && host.phase() == AppPhase::closed) return 0;
            write_error(options, s.what);
            return static_cast<int>(s.code);
        }
    }
    return 0;
}

}  // namespace

extern "C" {

const NexusAppManifest* nexus_app_manifest(void) {
    static const uint32_t kReadVersions[] = {1u};
    static const uint32_t kWrittenVersions[] = {1u};
    static const NexusAppManifest kManifest = {
        static_cast<uint32_t>(sizeof(NexusAppManifest)),
        NEXUS_APP_ABI_VERSION,
        nexus::core::interface::kInterfaceMajor,
        0u,
        nexus::core::interface::kInterfaceMinor,
        nexus::core::interface::schema_build(),
        NEXUS_APP_VERSION_STR,
        kReadVersions,
        sizeof(kReadVersions) / sizeof(kReadVersions[0]),
        kWrittenVersions,
        sizeof(kWrittenVersions) / sizeof(kWrittenVersions[0]),
        1u,
    };
    return &kManifest;
}

int nexus_app_run_server(NexusAppRunOptions* options) {
    return run_side(Side::server, options);
}

int nexus_app_run_window(NexusAppRunOptions* options) {
    return run_side(Side::window, options);
}

}  // extern "C"
