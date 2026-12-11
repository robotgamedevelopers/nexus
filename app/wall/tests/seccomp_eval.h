#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <optional>
#include <vector>

#include "wall.h"

namespace wall_check {

using nexus::app::wall::BpfInsn;

// A classic-BPF evaluator for seccomp programs, written from the kernel's ABI (linux/filter.h, linux/seccomp.h,
// linux/audit.h, the arch syscall tables) and not from policy.cpp's constants, so the walk reads what the program
// does rather than what the planner says it does. It knows the opcodes a seccomp filter may use for this purpose
// (LD W ABS, ALU AND K, JA, JEQ/JGT/JGE/JSET K, RET K); anything else, a load past seccomp_data, or running off the
// end returns no result.
struct SeccompData {
    std::uint32_t nr = 0;
    std::uint32_t arch = 0;
    std::uint64_t ip = 0;
    std::array<std::uint64_t, 6> args{};
};

inline std::optional<std::uint32_t> run_seccomp(const std::vector<BpfInsn>& prog, const SeccompData& d) {
    unsigned char bytes[64];
    static_assert(sizeof(SeccompData) == 64, "seccomp_data is 64 bytes");
    std::memcpy(bytes, &d, sizeof bytes);
    std::uint32_t acc = 0;
    std::size_t pc = 0;
    for (std::size_t steps = 0; steps <= prog.size() && pc < prog.size(); ++steps) {
        const BpfInsn& in = prog[pc];
        switch (in.code) {
            case 0x20: {  // BPF_LD | BPF_W | BPF_ABS
                if (in.k > 60 || (in.k % 4) != 0) return std::nullopt;
                std::memcpy(&acc, bytes + in.k, 4);
                ++pc;
                break;
            }
            case 0x54:  // BPF_ALU | BPF_AND | BPF_K
                acc &= in.k;
                ++pc;
                break;
            case 0x05:  // BPF_JMP | BPF_JA
                pc += 1u + static_cast<std::size_t>(in.k);
                break;
            case 0x15:  // BPF_JMP | BPF_JEQ | BPF_K
                pc += 1u + (acc == in.k ? in.jt : in.jf);
                break;
            case 0x25:  // BPF_JMP | BPF_JGT | BPF_K
                pc += 1u + (acc > in.k ? in.jt : in.jf);
                break;
            case 0x35:  // BPF_JMP | BPF_JGE | BPF_K
                pc += 1u + (acc >= in.k ? in.jt : in.jf);
                break;
            case 0x45:  // BPF_JMP | BPF_JSET | BPF_K
                pc += 1u + ((acc & in.k) != 0 ? in.jt : in.jf);
                break;
            case 0x06:  // BPF_RET | BPF_K
                return in.k;
            default:
                return std::nullopt;
        }
    }
    return std::nullopt;
}

}  // namespace wall_check
