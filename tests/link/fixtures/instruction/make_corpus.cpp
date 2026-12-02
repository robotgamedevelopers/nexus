// Writes corpus.txt: mosh's Instruction message (mosh-1.4.0 src/protobufs/transportinstruction.proto) as the real
// protobuf runtime encodes and decodes it. It is how the bytes in corpus.txt were made, kept beside them; it is not
// built by nexus, which has no protobuf (src/link/instruction/transportinstruction.pb.h is nexus's own codec, and
// tests/link/instruction_unit.cpp holds it to this corpus).
//
// Made on macOS with Homebrew's protobuf 36.2 (libprotobuf-lite 36.2.0, the library Nexus.app loaded until the codec
// replaced it), from a checkout of mosh at bc73a26 (mosh-1.4.0):
//
//   protoc --cpp_out=OUT -I MOSH/src/protobufs MOSH/src/protobufs/transportinstruction.proto
//   c++ -std=c++20 -O1 -I OUT OUT/transportinstruction.pb.cc make_corpus.cpp \
//       $(pkg-config --cflags --libs protobuf-lite) -o make_corpus
//   ./make_corpus > corpus.txt
//
// Every case is one line: a name, the input bytes in hex, then either `refused` or `ok` with the seven fields and the
// bytes protobuf writes back when the parsed message is serialized again. A field is `-` when absent; a bytes field
// present but empty is `.`. Deterministic: the random cases come from fixed seeds.

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "transportinstruction.pb.h"

using TransportBuffers::Instruction;

namespace {

struct Rng {
    std::uint64_t s;
    std::uint64_t next() {
        std::uint64_t z = (s += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    std::uint64_t below(std::uint64_t n) { return next() % n; }
};

std::string hex(const std::string& bytes) {
    if (bytes.empty())
        return ".";
    static const char* digits = "0123456789abcdef";
    std::string out;
    for (unsigned char c : bytes) {
        out += digits[c >> 4];
        out += digits[c & 15];
    }
    return out;
}

std::string varint(std::uint64_t v) {
    std::string out;
    while (v >= 0x80) {
        out += static_cast<char>((v & 0x7F) | 0x80);
        v >>= 7;
    }
    out += static_cast<char>(v);
    return out;
}

std::string tag(std::uint64_t field, int wire) { return varint((field << 3) | static_cast<std::uint64_t>(wire)); }

std::string bytesOf(std::initializer_list<int> list) {
    std::string out;
    for (int b : list)
        out += static_cast<char>(b);
    return out;
}

void emit(const std::string& name, const std::string& input) {
    Instruction m;
    if (!m.ParseFromString(input)) {
        std::printf("%s %s refused\n", name.c_str(), hex(input).c_str());
        return;
    }
    auto num = [](bool has, std::uint64_t v) { return has ? std::to_string(v) : std::string("-"); };
    auto str = [](bool has, const std::string& v) { return has ? hex(v) : std::string("-"); };
    std::printf("%s %s ok %s %s %s %s %s %s %s %s\n", name.c_str(), hex(input).c_str(),
        num(m.has_protocol_version(), m.protocol_version()).c_str(), num(m.has_old_num(), m.old_num()).c_str(),
        num(m.has_new_num(), m.new_num()).c_str(), num(m.has_ack_num(), m.ack_num()).c_str(),
        num(m.has_throwaway_num(), m.throwaway_num()).c_str(), str(m.has_diff(), m.diff()).c_str(),
        str(m.has_chaff(), m.chaff()).c_str(), hex(m.SerializeAsString()).c_str());
}

std::string randomBytes(Rng& r, std::size_t n) {
    std::string out(n, '\0');
    for (auto& c : out)
        c = static_cast<char>(r.below(256));
    return out;
}

// A value of a random bit length, so that every varint length appears.
std::uint64_t randomValue(Rng& r) {
    int bits = static_cast<int>(r.below(65));
    if (bits == 0)
        return 0;
    std::uint64_t v = r.next();
    return bits == 64 ? v : (v & ((1ull << bits) - 1));
}

Instruction randomInstruction(Rng& r) {
    Instruction m;
    if (r.below(4) != 0)
        m.set_protocol_version(static_cast<std::uint32_t>(randomValue(r)));
    if (r.below(4) != 0)
        m.set_old_num(randomValue(r));
    if (r.below(4) != 0)
        m.set_new_num(randomValue(r));
    if (r.below(4) != 0)
        m.set_ack_num(randomValue(r));
    if (r.below(4) != 0)
        m.set_throwaway_num(randomValue(r));
    if (r.below(4) != 0)
        m.set_diff(randomBytes(r, r.below(300)));
    if (r.below(4) != 0)
        m.set_chaff(randomBytes(r, r.below(17)));
    return m;
}

}  // namespace

int main() {
    std::printf("# mosh's Instruction as protobuf 36.2 (libprotobuf-lite) encodes and decodes it: see make_corpus.cpp\n");

    // ---- encodings: messages built with protobuf's setters, serialized ----
    std::vector<std::pair<std::string, std::string>> golden;
    {
        Instruction m;  // what mosh sends: all seven set (transportsender-impl.h send_in_fragments)
        m.set_protocol_version(2);
        m.set_old_num(5);
        m.set_new_num(7);
        m.set_ack_num(6);
        m.set_throwaway_num(3);
        m.set_diff(std::string("\x0a\x05hello\x00\xff", 9));
        m.set_chaff(bytesOf({0x13, 0x37, 0xc0}));
        golden.emplace_back("mosh_typical", m.SerializeAsString());
    }
    {
        Instruction m;  // a heartbeat: an empty diff, no chaff drawn
        m.set_protocol_version(2);
        m.set_old_num(40);
        m.set_new_num(40);
        m.set_ack_num(39);
        m.set_throwaway_num(38);
        m.set_diff("");
        m.set_chaff("");
        golden.emplace_back("mosh_heartbeat", m.SerializeAsString());
    }
    {
        Instruction m;  // the shutdown instruction's numbers
        m.set_protocol_version(2);
        m.set_old_num(12);
        m.set_new_num(UINT64_MAX);
        m.set_ack_num(UINT64_MAX);
        m.set_throwaway_num(12);
        m.set_diff("");
        m.set_chaff(std::string(16, '\x5a'));
        golden.emplace_back("mosh_shutdown", m.SerializeAsString());
    }
    {
        Instruction m;
        m.set_protocol_version(0);
        m.set_old_num(0);
        m.set_new_num(0);
        m.set_ack_num(0);
        m.set_throwaway_num(0);
        m.set_diff("");
        m.set_chaff("");
        golden.emplace_back("all_zero", m.SerializeAsString());
    }
    golden.emplace_back("empty", Instruction().SerializeAsString());
    {
        Instruction m;
        m.set_protocol_version(UINT32_MAX);
        m.set_old_num(UINT64_MAX);
        m.set_new_num(UINT64_MAX - 1);
        m.set_ack_num(1ull << 63);
        m.set_throwaway_num((1ull << 63) - 1);
        m.set_diff(std::string(1, '\0'));
        m.set_chaff(std::string(1, '\xff'));
        golden.emplace_back("max_values", m.SerializeAsString());
    }
    for (int field = 1; field <= 7; ++field) {
        Instruction m;
        switch (field) {
        case 1: m.set_protocol_version(300); break;
        case 2: m.set_old_num(1ull << 35); break;
        case 3: m.set_new_num(127); break;
        case 4: m.set_ack_num(128); break;
        case 5: m.set_throwaway_num(16384); break;
        case 6: m.set_diff("only the diff"); break;
        case 7: m.set_chaff("c"); break;
        }
        golden.emplace_back("only_field_" + std::to_string(field), m.SerializeAsString());
    }
    {
        Rng r{0x6e657875735f3031ull};
        Instruction m;
        m.set_protocol_version(2);
        m.set_old_num(1000);
        m.set_new_num(1001);
        m.set_ack_num(999);
        m.set_throwaway_num(900);
        m.set_diff(randomBytes(r, 200));  // a two-byte length
        m.set_chaff(randomBytes(r, 9));
        golden.emplace_back("diff_200", m.SerializeAsString());
        m.set_diff(randomBytes(r, 20000));  // a three-byte length
        golden.emplace_back("diff_20000", m.SerializeAsString());
    }
    {
        Rng r{0x6e657875735f3032ull};
        for (int i = 0; i < 48; ++i)
            golden.emplace_back("random_" + std::to_string(i), randomInstruction(r).SerializeAsString());
    }
    for (auto& [name, bytes] : golden)
        emit("encode_" + name, bytes);

    // ---- decodings: inputs protobuf's own encoder never writes ----
    const std::string typical = golden[0].second;
    std::vector<std::pair<std::string, std::string>> crafted = {
        {"unknown_varint", typical + tag(8, 0) + varint(300)},
        {"unknown_fixed64", tag(9, 1) + std::string(8, '\x11') + typical},
        {"unknown_fixed32", typical.substr(0, 2) + tag(10, 5) + std::string(4, '\x22') + typical.substr(2)},
        {"unknown_bytes", typical + tag(11, 2) + varint(3) + "abc"},
        {"unknown_empty_bytes", tag(11, 2) + varint(0) + typical},
        {"unknown_group", typical + tag(12, 3) + tag(1, 0) + varint(5) + tag(12, 4)},
        {"unknown_group_nested", tag(12, 3) + tag(13, 3) + tag(2, 2) + varint(1) + "x" + tag(13, 4) +
                                     tag(3, 1) + std::string(8, '\0') + tag(12, 4) + typical},
        {"unknown_group_empty", tag(12, 3) + tag(12, 4)},
        {"unknown_group_known_number_inside", tag(12, 3) + tag(1, 0) + varint(9) + tag(12, 4)},
        {"unknown_max_field_number", typical + tag(536870911, 0) + varint(1)},
        {"unknown_non_minimal_varint", tag(8, 0) + bytesOf({0x81, 0x80, 0x00})},
        {"unknown_non_minimal_tag", bytesOf({0xc0, 0x80, 0x00}) + varint(4)},
        {"unknown_many", tag(20, 0) + varint(1) + tag(21, 5) + "abcd" + tag(22, 2) + varint(2) + "zz" + typical +
                             tag(23, 1) + "12345678"},
        {"known_wrong_wire_varint_as_bytes", tag(1, 2) + varint(1) + "x" + typical},
        {"known_wrong_wire_bytes_as_varint", tag(6, 0) + varint(7)},
        {"known_wrong_wire_fixed64", tag(2, 1) + std::string(8, '\x01')},
        {"known_wrong_wire_fixed32", tag(7, 5) + std::string(4, '\x01')},
        {"known_as_group", tag(3, 3) + tag(3, 4)},
        {"duplicate_scalar_last_wins", tag(2, 0) + varint(1) + tag(2, 0) + varint(2)},
        {"duplicate_bytes_last_wins", tag(6, 2) + varint(1) + "a" + tag(6, 2) + varint(2) + "bc"},
        {"reversed_order", tag(7, 2) + varint(1) + "c" + tag(6, 2) + varint(1) + "d" + tag(5, 0) + varint(5) +
                               tag(4, 0) + varint(4) + tag(3, 0) + varint(3) + tag(2, 0) + varint(2) + tag(1, 0) +
                               varint(1)},
        {"uint32_overflow_truncates", tag(1, 0) + varint((1ull << 32) + 5)},
        {"uint32_all_bits", tag(1, 0) + varint(UINT64_MAX)},
        {"non_minimal_value", tag(2, 0) + bytesOf({0x85, 0x80, 0x80, 0x00})},
        {"varint_ten_bytes", tag(3, 0) + bytesOf({0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x01})},
        {"varint_ten_bytes_high_bits", tag(3, 0) + bytesOf({0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                                                            0x7f})},
        {"varint_ten_bytes_zero_tail", tag(3, 0) + bytesOf({0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80,
                                                            0x00})},
        {"varint_eleven_bytes", tag(3, 0) + bytesOf({0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x81,
                                                     0x01})},
        {"varint_truncated", tag(3, 0) + bytesOf({0xff, 0xff})},
        {"field_zero", tag(0, 0) + varint(1)},
        {"field_zero_bytes", tag(0, 2) + varint(0)},
        {"wire_type_6", tag(8, 6) + varint(1)},
        {"wire_type_7", tag(1, 7)},
        {"end_group_at_top", typical + tag(12, 4)},
        {"end_group_only", tag(1, 4)},
        {"group_mismatched_end", tag(12, 3) + tag(13, 4)},
        {"group_unterminated", tag(12, 3) + tag(1, 0) + varint(1)},
        {"group_bad_inside", tag(12, 3) + tag(1, 7) + tag(12, 4)},
        {"length_past_end", tag(6, 2) + varint(5) + "abc"},
        {"length_huge", tag(6, 2) + varint(0xFFFFFFFFull) + "abc"},
        {"length_2_31", tag(6, 2) + varint(1ull << 31) + "abc"},
        {"length_2_63", tag(6, 2) + varint(1ull << 63)},
        {"length_truncated_varint", tag(6, 2) + bytesOf({0x80})},
        {"length_non_minimal_five_bytes", tag(6, 2) + bytesOf({0x83, 0x80, 0x80, 0x80, 0x00}) + "abc"},
        {"length_five_bytes_2_31", tag(6, 2) + bytesOf({0x83, 0x80, 0x80, 0x80, 0x08}) + "abc"},
        {"length_six_bytes", tag(6, 2) + bytesOf({0x83, 0x80, 0x80, 0x80, 0x80, 0x00}) + "abc"},
        {"unknown_length_non_minimal", tag(11, 2) + bytesOf({0x82, 0x00}) + "ab"},
        {"unknown_length_past_end", tag(11, 2) + varint(9) + "abc"},
        {"fixed64_truncated", tag(9, 1) + "1234567"},
        {"fixed32_truncated", tag(10, 5) + "123"},
        {"tag_truncated", bytesOf({0x80})},
        {"tag_five_bytes", bytesOf({0x88, 0x80, 0x80, 0x80, 0x00}) + varint(1)},
        {"tag_five_bytes_high", bytesOf({0x88, 0x80, 0x80, 0x80, 0x10}) + varint(1)},
        {"tag_six_bytes", bytesOf({0x88, 0x80, 0x80, 0x80, 0x80, 0x00}) + varint(1)},
        {"tag_field_past_max", tag(536870912, 0) + varint(1)},
        {"single_zero_byte", bytesOf({0x00})},
    };
    {
        // Groups nested up to and past protobuf's recursion limit (100).
        for (int depth : {1, 2, 99, 100, 101, 120}) {
            std::string nested;
            for (int i = 0; i < depth; ++i)
                nested += tag(12, 3);
            for (int i = 0; i < depth; ++i)
                nested += tag(12, 4);
            crafted.emplace_back("group_nested_" + std::to_string(depth), nested);
        }
    }
    for (auto& [name, bytes] : crafted)
        emit("decode_" + name, bytes);

    // ---- every prefix of what mosh sends, and of the largest values ----
    for (const auto& index : {0, 5}) {
        const std::string& whole = golden[static_cast<std::size_t>(index)].second;
        for (std::size_t n = 0; n < whole.size(); ++n)
            emit("prefix_" + golden[static_cast<std::size_t>(index)].first + "_" + std::to_string(n), whole.substr(0, n));
    }

    // ---- mutations: bytes flipped, inserted, removed, and pure noise; fixed seeds ----
    {
        Rng r{0x6e657875735f3033ull};
        for (int i = 0; i < 400; ++i) {
            std::size_t pick = r.below(golden.size());
            if (golden[pick].first == "diff_20000")  // its 20 kB once is enough
                pick = 0;
            std::string m = golden[pick].second;
            int edits = 1 + static_cast<int>(r.below(4));
            for (int e = 0; e < edits; ++e) {
                std::uint64_t kind = r.below(4);
                std::size_t at = m.empty() ? 0 : r.below(m.size());
                if (kind == 0 && !m.empty())
                    m[at] = static_cast<char>(m[at] ^ static_cast<char>(1 << r.below(8)));
                else if (kind == 1 && !m.empty())
                    m[at] = static_cast<char>(r.below(256));
                else if (kind == 2)
                    m.insert(at, 1, static_cast<char>(r.below(256)));
                else if (!m.empty())
                    m.erase(at, 1);
            }
            emit("mutate_" + std::to_string(i), m);
        }
        for (int i = 0; i < 300; ++i) {
            std::string m;
            std::size_t n = r.below(24);
            for (std::size_t k = 0; k < n; ++k) {
                // Lean towards plausible tags so that more noise gets past the first byte.
                if (r.below(3) == 0)
                    m += tag(1 + r.below(14), static_cast<int>(r.below(8)));
                else
                    m += static_cast<char>(r.below(256));
            }
            emit("noise_" + std::to_string(i), m);
        }
    }
    return 0;
}
