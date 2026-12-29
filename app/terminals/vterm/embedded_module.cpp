// See vterm_module.h. NEXUS_TERMINAL_MODULE_PATH is the module this build made (CMakeLists.txt).
#include "vterm_module.h"

#include "app/engine/private_module.h"

#include <dlfcn.h>

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>

#if defined(__APPLE__)
__asm__(
    ".section __TEXT,__const\n"
    ".globl _nexus_terminal_module_begin\n.private_extern _nexus_terminal_module_begin\n"
    ".globl _nexus_terminal_module_end\n.private_extern _nexus_terminal_module_end\n"
    ".p2align 4\n_nexus_terminal_module_begin:\n.incbin \"" NEXUS_TERMINAL_MODULE_PATH "\"\n"
    "_nexus_terminal_module_end:\n.byte 0\n.text\n");
#else
__asm__(
    ".pushsection .rodata\n"
    ".globl nexus_terminal_module_begin\n.hidden nexus_terminal_module_begin\n"
    ".globl nexus_terminal_module_end\n.hidden nexus_terminal_module_end\n"
    ".balign 16\nnexus_terminal_module_begin:\n.incbin \"" NEXUS_TERMINAL_MODULE_PATH "\"\n"
    "nexus_terminal_module_end:\n.byte 0\n.popsection\n");
#endif

extern "C" {
extern const std::uint8_t nexus_terminal_module_begin[] __attribute__((visibility("hidden")));
extern const std::uint8_t nexus_terminal_module_end[] __attribute__((visibility("hidden")));
}

namespace nexus::app::terminals {

ScreenFactory vterm_screens() {
    return [](std::uint32_t columns, std::uint32_t rows, std::string& error) -> std::unique_ptr<TerminalScreen> {
        using Create = TerminalScreen* (*)(std::uint32_t, std::uint32_t);
        static std::mutex mu;
        static Create create = nullptr;     // loaded once, for the process's life
        const std::lock_guard<std::mutex> g(mu);
        if (create == nullptr) {
            const auto size = static_cast<std::size_t>(nexus_terminal_module_end - nexus_terminal_module_begin);
            void* handle = engine::load_private_module(nexus_terminal_module_begin, size, "terminal", error);
            if (handle == nullptr) return nullptr;
            create = reinterpret_cast<Create>(::dlsym(handle, "nexus_terminal_screen_create"));
            if (create == nullptr) {
                error = "the terminal module makes no screen";
                return nullptr;
            }
        }
        return std::unique_ptr<TerminalScreen>(create(columns, rows));
    };
}

}  // namespace nexus::app::terminals
