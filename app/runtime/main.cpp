// nexus application, layer A1: thin host launcher for app server and app window processes.
#include "app/runtime/loader.h"
#include "core/interface/interface.h"
#include "core/platform/platform.h"

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string>

#ifndef NEXUS_DEFAULT_APP_MODULE
#  if defined(_WIN32)
#    define NEXUS_DEFAULT_APP_MODULE "nexus_application.dll"
#  elif defined(__APPLE__)
#    define NEXUS_DEFAULT_APP_MODULE "libnexus_application.dylib"
#  else
#    define NEXUS_DEFAULT_APP_MODULE "libnexus_application.so"
#  endif
#endif

namespace {

using nexus::app::runtime::AppModule;
using nexus::core::interface::Side;
using nexus::core::platform::Handle;
using nexus::core::platform::Status;

bool parse_u64(const char* text, std::uint64_t& out) {
    if (text == nullptr || text[0] == '\0') return false;
    for (const char* p = text; *p != '\0'; ++p) {
        if (*p < '0' || *p > '9') return false;
    }
    errno = 0;
    char* end = nullptr;
    const unsigned long long val = std::strtoull(text, &end, 10);
    if (errno == ERANGE || end == text || *end != '\0') return false;
    out = static_cast<std::uint64_t>(val);
    return true;
}

bool parse_i64(const char* text, std::int64_t& out) {
    if (text == nullptr || text[0] == '\0') return false;
    const char* p = text;
    if (*p == '-') ++p;
    if (*p == '\0') return false;
    for (; *p != '\0'; ++p) {
        if (*p < '0' || *p > '9') return false;
    }
    errno = 0;
    char* end = nullptr;
    const long long val = std::strtoll(text, &end, 10);
    if (errno == ERANGE || end == text || *end != '\0') return false;
    out = static_cast<std::int64_t>(val);
    return true;
}

int usage() {
    std::cerr << "usage: nexus_app_host <server|window> [--module PATH] [--socket PATH | --fd N] "
                 "[--expect-handover] [--expected-held N] [--heartbeat-timeout-ms N] [--check-only]\n";
    return 2;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) return usage();
    const std::string mode = argv[1];
    Side side = Side::server;
    if (mode == "server") {
        side = Side::server;
    } else if (mode == "window") {
        side = Side::window;
    } else {
        return usage();
    }

    std::string module_path = NEXUS_DEFAULT_APP_MODULE;
    std::string socket_path;
    std::int64_t raw_fd = -1;
    bool has_fd = false;
    bool expect_handover = false;
    bool check_only = false;
    std::uint32_t expected_held = 0;
    std::uint64_t heartbeat_timeout_ms = 0;

    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        auto need_val = [&](const char*& val) -> bool {
            if (i + 1 >= argc) return false;
            val = argv[++i];
            return true;
        };
        if (arg == "--module") {
            const char* v = nullptr;
            if (!need_val(v)) return usage();
            module_path = v;
        } else if (arg == "--socket") {
            const char* v = nullptr;
            if (!need_val(v)) return usage();
            socket_path = v;
        } else if (arg == "--fd") {
            const char* v = nullptr;
            if (!need_val(v) || !parse_i64(v, raw_fd)) return usage();
            has_fd = true;
        } else if (arg == "--expect-handover") {
            expect_handover = true;
        } else if (arg == "--expected-held") {
            const char* v = nullptr;
            std::uint64_t parsed = 0;
            if (!need_val(v) || !parse_u64(v, parsed) || parsed > std::numeric_limits<std::uint32_t>::max()) {
                return usage();
            }
            expected_held = static_cast<std::uint32_t>(parsed);
        } else if (arg == "--heartbeat-timeout-ms") {
            const char* v = nullptr;
            if (!need_val(v) || !parse_u64(v, heartbeat_timeout_ms)) return usage();
        } else if (arg == "--check-only") {
            check_only = true;
        } else {
            return usage();
        }
    }

    AppModule mod;
    if (Status s = AppModule::load(module_path, mod); !s.ok()) {
        std::cerr << s.what << "\n";
        return 1;
    }

    if (check_only) {
        const auto& m = mod.manifest();
        std::cout << "ok app_version=" << m.app_version << " core=" << m.core_major << "." << m.core_min_minor
                  << ".." << m.core_minor << " schema=" << m.schema_build << " write=" << m.record_write << "\n";
        return 0;
    }

    Handle conn;
    if (!socket_path.empty() && has_fd) {
        std::cerr << "nexus_app_host: pass either --socket or --fd, not both\n";
        return 2;
    }
    if (!socket_path.empty()) {
        if (Status cs = nexus::core::platform::connect_local(socket_path, conn); !cs.ok()) {
            std::cerr << cs.what << "\n";
            return 1;
        }
    } else if (has_fd) {
        conn.reset(static_cast<nexus::core::platform::native_handle>(raw_fd));
    } else {
        std::cerr << "nexus_app_host: --socket or --fd required unless --check-only\n";
        return 2;
    }

    if (Status rs = mod.run(side, conn, expect_handover, expected_held, heartbeat_timeout_ms); !rs.ok()) {
        std::cerr << rs.what << "\n";
        return 1;
    }
    return 0;
}
