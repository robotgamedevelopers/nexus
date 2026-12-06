#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "fuzz_boot_and_supervisor.h"
#include "fuzz_common.h"
#include "fuzz_core_record.h"
#include "fuzz_interface_frame.h"
#include "interface/interface.h"
#include "link/link.h"
#include "record/record.h"

namespace fs = std::filesystem;

namespace {

void write_seed(const fs::path& dir, const std::string& name, const std::vector<std::uint8_t>& bytes) {
    fs::create_directories(dir);
    std::ofstream f(dir / name, std::ios::binary | std::ios::trunc);
    if (!bytes.empty()) {
        f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
}

void write_seed_str(const fs::path& dir, const std::string& name, const std::string& s) {
    write_seed(dir, name, std::vector<std::uint8_t>(s.begin(), s.end()));
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: fuzz_seed_gen OUT_DIR\n");
        return 2;
    }
    const fs::path root(argv[1]);

    // 1. link_packet seeds: valid encoded WireDiff, valid WireInstruction, valid fragment frames, multi-op bursts
    {
        using namespace nexus::core::link;
        const fs::path d = root / "link_packet";
        WireDiff diff;
        diff.opens.push_back({1, "pty-main"});
        diff.chunks.push_back({1, 0, {'h', 'e', 'l', 'l', 'o'}});
        diff.acks.push_back({1, 5, 4096});
        diff.closes.push_back({1, 5});
        std::vector<std::uint8_t> diff_bytes;
        (void)encode_diff(diff, diff_bytes);
        write_seed(d, "seed_diff", diff_bytes);

        WireInstruction inst{kProtocolVersion, 0, 1, 0, 0, diff_bytes, {1, 2, 3, 4}};
        std::vector<std::uint8_t> inst_bytes;
        (void)encode_instruction(inst, inst_bytes);
        write_seed(d, "seed_instruction", inst_bytes);

        std::vector<std::vector<std::uint8_t>> frames;
        (void)slice_fragments(7, 100, 99, inst_bytes, 64, frames);
        if (!frames.empty()) write_seed(d, "seed_frag0", frames[0]);

        // Multi-op burst byte script targeting modes 1, 2, 3, 4, 5
        std::vector<std::uint8_t> burst;
        burst.push_back(0x00);
        burst.push_back(0x20);
        burst.push_back(0x10);
        burst.push_back(0x40);
        auto add_op = [&](std::uint8_t op, const std::vector<std::uint8_t>& chunk) {
            burst.push_back(op);
            burst.push_back(static_cast<std::uint8_t>(chunk.size() & 0xFFu));
            burst.push_back(static_cast<std::uint8_t>(chunk.size() >> 8));
            burst.insert(burst.end(), chunk.begin(), chunk.end());
        };
        add_op(0x03, {1, 0, 2, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 'a', 'b'});
        add_op(0x02, diff_bytes);
        add_op(0x04, {1, 0, 0, 1, 'x', 'y'});
        add_op(0x0D, {'z'});
        write_seed(d, "seed_burst", burst);
    }

    // 2. interface_frame seeds: encoded Manifest, Hello, Input, ProcessRequest, Surface, framed NI streams
    {
        using namespace nexus::core::interface;
        const fs::path d = root / "interface_frame";
        Manifest man{1, 0, 0, schema_build(), {1, 2}, 2};
        std::vector<std::uint8_t> mb;
        (void)encode_manifest(man, mb);
        write_seed(d, "seed_manifest", mb);

        Message msg;
        msg.kind = MessageKind::hello;
        msg.hello = {Side::window, 1, 0, 0, schema_build(), {1}};
        std::vector<std::uint8_t> hb;
        (void)encode_message(msg, kMaxFrameBytes, hb);
        write_seed(d, "seed_hello", hb);

        std::vector<std::uint8_t> ni_stream;
        ni_stream.push_back(0x00);  // mode 0, role core
        nexus::core::fuzz::append_ni_frame(ni_stream, 0, 0, static_cast<std::uint32_t>(hb.size()), hb.data(), hb.size());
        Message inp;
        inp.kind = MessageKind::input;
        inp.input.kind = InputKind::key_down;
        inp.input.modifiers = mod::control | mod::alt | mod::shift;
        inp.input.key_code = 0x29;
        inp.input.key_sym = 27;
        std::vector<std::uint8_t> ib;
        (void)encode_message(inp, kMaxFrameBytes, ib);
        nexus::core::fuzz::append_ni_frame(ni_stream, 0, 0, static_cast<std::uint32_t>(ib.size()), ib.data(), ib.size());
        write_seed(d, "seed_ni_stream", ni_stream);

        std::vector<std::uint8_t> mode1_stream;
        mode1_stream.push_back(0x01);  // mode 1
        mode1_stream.push_back(0x01);  // fflags
        mode1_stream.push_back(static_cast<std::uint8_t>(ib.size() & 0xFFu));
        mode1_stream.push_back(static_cast<std::uint8_t>(ib.size() >> 8));
        mode1_stream.insert(mode1_stream.end(), ib.begin(), ib.end());
        write_seed(d, "seed_mode1", mode1_stream);
    }

    // 3. core_record seeds: valid encoded NXCR record, raw schema payload, valid config text
    {
        using namespace nexus::core::record;
        const fs::path d = root / "core_record";
        CoreRecord rec;
        rec.last_good = {"0123456789abcdef", "/opt/nexus/cores/0123456789abcdef/core", 1, 0, 1, 1};
        rec.shun.push_back({"fedcba9876543210", "timeout", 1000, 2});
        rec.probation = {true, {"1111222233334444", "/opt/nexus/cores/1111222233334444/core", 1, 0, 2, 1},
                         2000, 122000, "0123456789abcdef"};
        rec.held_processes.push_back({"pty1", "pty", "shell", 999, 42, 3, {1, 2, 3}});
        rec.has_handover = true;
        rec.handover = {9, 8, 7, 6};
        std::string enc;
        if (encode(rec, enc).ok()) {
            write_seed_str(d, "seed_nxcr", enc);
            if (enc.size() > 16) write_seed_str(d, "seed_schema", enc.substr(16));
        }
        write_seed_str(d, "seed_config",
                       "# sample config\nfirst_start_deadline_ms 30000\nfirst_start_poll_ms 50\n"
                       "probation_ms 120000\nrescue_cli_path /usr/local/bin/nexus-rescue\n");
    }

    // 4. boot_and_supervisor seeds
    {
        const fs::path d = root / "boot_and_supervisor";
        write_seed(d, "seed_empty", {});
        write_seed_str(d, "seed_sup",
                       std::string("\x1f", 1) + std::string("0123456789abcdef\n", 17) +
                           std::string("fedcba9876543210\n", 17) + std::string("\x03\x10" "ELF", 5) +
                           "NXSUP1\nlast_good aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\n"
                           "probation -\nrescue_build -\nrescue_reason -\nnext_frame_seq 5\n"
                           "handover 0102\n");
    }

    // 5. crypto_ocb seeds covering 128/256, 1..15 nonces, boundaries, in-place, bundled
    {
        const fs::path d = root / "crypto_ocb";
        write_seed(d, "seed_128_b1", {0x0F, 11, 0, 0, 0, 0, 0x12, 0x34, 1, 0xAA, 0xBB, 0xCC});
        write_seed(d, "seed_256_b2", {0x0E, 14, 16, 0, 16, 0, 0x55, 0x77, 3, 1, 2, 3, 4, 5, 6, 7, 8});
        write_seed(d, "seed_256_large", {0x0A, 0, 14, 0, 17, 0, 0x00, 0x00, 7, 9, 8, 7, 6});
        write_seed(d, "seed_256_4k", {0x0E, 11, 16, 0, 15, 0, 0x11, 0x22, 5, 4, 3, 2, 1});
    }

    return 0;
}
