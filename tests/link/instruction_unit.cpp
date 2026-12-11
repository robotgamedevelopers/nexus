// Unit tests of mosh's Instruction message written by hand (src/link/instruction/transportinstruction.pb.h), the codec
// that replaced protobuf on the link: held to the bytes and answers of the real protobuf runtime
// (fixtures/instruction/corpus.txt, made by make_corpus.cpp beside it), then to its own round trip, every prefix,
// lengths that run past the end and random noise from fixed seeds, and through mosh's own fragmenter, compressor and
// reassembly, so that a window and a server of either side of the change read each other. No time, no sockets, no
// network: every input is a string in memory, parsed from a buffer of its exact size, so a sanitizer sees any read
// past its end.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "compressor.h"
#include "transportfragment.h"
#include "transportinstruction.pb.h"

#ifndef NEXUS_INSTRUCTION_FIXTURES
#error "NEXUS_INSTRUCTION_FIXTURES names the corpus's directory (tests/link/CMakeLists.txt)"
#endif

namespace {

using TransportBuffers::Instruction;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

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

// Parses from a heap buffer of exactly the input's size: a read past the end is a read past the allocation.
bool parse(const std::string& bytes, Instruction& m) {
    std::vector<unsigned char> exact(bytes.begin(), bytes.end());
    return m.ParseFromArray(exact.empty() ? nullptr : exact.data(), exact.size());
}

std::string unhex(const std::string& text) {
    if (text == ".")
        return {};
    std::string out;
    for (std::size_t i = 0; i + 1 < text.size(); i += 2)
        out += static_cast<char>(std::stoi(text.substr(i, 2), nullptr, 16));
    return out;
}

// One corpus line: a name, the input, and protobuf's answer.
struct Case {
    std::string name;
    std::string input;
    bool ok = false;
    std::string fields[7];  // as written: a number, `-` for absent, or hex (`.` for empty)
    std::string reencoded;
};

std::vector<Case> loadCorpus() {
    std::vector<Case> cases;
    std::ifstream file(std::string(NEXUS_INSTRUCTION_FIXTURES) + "/corpus.txt");
    if (!file) {
        std::fprintf(stderr, "instruction_unit: cannot open %s/corpus.txt\n", NEXUS_INSTRUCTION_FIXTURES);
        ++failures;
        return cases;
    }
    std::string line;
    while (std::getline(file, line)) {
        if (line.empty() || line[0] == '#')
            continue;
        std::istringstream words(line);
        Case c;
        std::string input, verdict;
        words >> c.name >> input >> verdict;
        c.input = unhex(input);
        c.ok = verdict == "ok";
        if (c.ok) {
            for (auto& f : c.fields)
                words >> f;
            std::string re;
            words >> re;
            c.reencoded = unhex(re);
        }
        if (!c.ok && verdict != "refused") {
            std::fprintf(stderr, "instruction_unit: corpus line %s has no verdict\n", c.name.c_str());
            ++failures;
        }
        cases.push_back(std::move(c));
    }
    return cases;
}

std::string numberField(bool has, std::uint64_t value) { return has ? std::to_string(value) : "-"; }

std::string hexField(bool has, const std::string& bytes) {
    if (!has)
        return "-";
    if (bytes.empty())
        return ".";
    static const char* digits = "0123456789abcdef";
    std::string out;
    for (char raw_c : bytes) {
        const auto c = static_cast<unsigned char>(raw_c);
        out += digits[c >> 4];
        out += digits[c & 15];
    }
    return out;
}

bool sameFields(const Instruction& m, const std::string (&f)[7]) {
    return numberField(m.has_protocol_version(), m.protocol_version()) == f[0] &&
        numberField(m.has_old_num(), m.old_num()) == f[1] && numberField(m.has_new_num(), m.new_num()) == f[2] &&
        numberField(m.has_ack_num(), m.ack_num()) == f[3] &&
        numberField(m.has_throwaway_num(), m.throwaway_num()) == f[4] && hexField(m.has_diff(), m.diff()) == f[5] &&
        hexField(m.has_chaff(), m.chaff()) == f[6];
}

bool sameMessage(const Instruction& a, const Instruction& b) {
    return a.has_protocol_version() == b.has_protocol_version() && a.protocol_version() == b.protocol_version() &&
        a.has_old_num() == b.has_old_num() && a.old_num() == b.old_num() && a.has_new_num() == b.has_new_num() &&
        a.new_num() == b.new_num() && a.has_ack_num() == b.has_ack_num() && a.ack_num() == b.ack_num() &&
        a.has_throwaway_num() == b.has_throwaway_num() && a.throwaway_num() == b.throwaway_num() &&
        a.has_diff() == b.has_diff() && a.diff() == b.diff() && a.has_chaff() == b.has_chaff() &&
        a.chaff() == b.chaff() && a.unknown_fields() == b.unknown_fields();
}

// The message the corpus's fields describe, built with the setters.
Instruction build(const std::string (&f)[7]) {
    Instruction m;
    if (f[0] != "-")
        m.set_protocol_version(static_cast<std::uint32_t>(std::stoull(f[0])));
    if (f[1] != "-")
        m.set_old_num(std::stoull(f[1]));
    if (f[2] != "-")
        m.set_new_num(std::stoull(f[2]));
    if (f[3] != "-")
        m.set_ack_num(std::stoull(f[3]));
    if (f[4] != "-")
        m.set_throwaway_num(std::stoull(f[4]));
    if (f[5] != "-")
        m.set_diff(unhex(f[5]));
    if (f[6] != "-")
        m.set_chaff(unhex(f[6]));
    return m;
}

Instruction moshInstruction(Rng& r) {
    Instruction m;  // as transportsender-impl.h send_in_fragments makes one
    m.set_protocol_version(2);
    m.set_old_num(r.next() >> r.below(64));
    m.set_new_num(r.next() >> r.below(64));
    m.set_ack_num(r.next() >> r.below(64));
    m.set_throwaway_num(r.next() >> r.below(64));
    std::string diff(r.below(4) == 0 ? r.below(5000) : r.below(64), '\0');
    for (auto& c : diff)
        c = static_cast<char>(r.below(256));
    m.set_diff(diff);
    std::string chaff(r.below(17), '\0');
    for (auto& c : chaff)
        c = static_cast<char>(r.below(256));
    m.set_chaff(chaff);
    return m;
}

const std::vector<Case>& corpus() {
    static const std::vector<Case> cases = loadCorpus();
    return cases;
}

// ---- the cases ----

// Every corpus input is taken or refused as protobuf did, to the same fields, and written back as protobuf wrote it.
void corpus_decodes_as_protobuf() {
    std::size_t ok = 0, refused = 0;
    for (const Case& c : corpus()) {
        Instruction m;
        const bool took = parse(c.input, m);
        if (took != c.ok) {
            std::fprintf(stderr, "  %s: protobuf %s it, the codec %s it\n", c.name.c_str(),
                c.ok ? "took" : "refused", took ? "took" : "refused");
            ++failures;
            continue;
        }
        if (!took) {
            ++refused;
            CHECK(m.SerializeAsString().empty());  // a refused input leaves the message empty
            continue;
        }
        ++ok;
        if (!sameFields(m, c.fields)) {
            std::fprintf(stderr, "  %s: fields differ from protobuf's\n", c.name.c_str());
            ++failures;
        }
        if (m.SerializeAsString() != c.reencoded) {
            std::fprintf(stderr, "  %s: written back differently from protobuf\n", c.name.c_str());
            ++failures;
        }
    }
    // The corpus is all there: a truncated file must not pass as a short one.
    CHECK(ok >= 250 && refused >= 600);
}

// What protobuf encoded from its setters the codec encodes from the same setters, byte for byte.
void corpus_encodes_as_protobuf() {
    std::size_t encodings = 0;
    for (const Case& c : corpus()) {
        if (c.name.rfind("encode_", 0) != 0)
            continue;
        ++encodings;
        CHECK(c.ok);
        if (build(c.fields).SerializeAsString() != c.input) {
            std::fprintf(stderr, "  %s: encoded differently from protobuf\n", c.name.c_str());
            ++failures;
        }
    }
    CHECK(encodings >= 60);
}

// Whatever the codec takes, it reads back to the same message from what it writes, and writes that back unchanged.
void round_trip_is_stable() {
    for (const Case& c : corpus()) {
        Instruction m;
        if (!parse(c.input, m))
            continue;
        const std::string once = m.SerializeAsString();
        Instruction again;
        CHECK(parse(once, again));
        CHECK(sameMessage(m, again));
        CHECK(again.SerializeAsString() == once);
    }
    Rng r{1};
    for (int i = 0; i < 2000; ++i) {
        const Instruction m = moshInstruction(r);
        Instruction back;
        CHECK(parse(m.SerializeAsString(), back));
        CHECK(sameMessage(m, back));
    }
}

// Copies and the empty message: mosh copies instructions (Fragmenter's last_instruction) and returns them by value.
void copy_clear_and_defaults() {
    Instruction empty;
    CHECK(!empty.has_protocol_version() && !empty.has_diff() && empty.diff().empty() && empty.old_num() == 0);
    CHECK(empty.SerializeAsString().empty());
    Rng r{2};
    Instruction m = moshInstruction(r);
    Instruction copy = m;
    CHECK(sameMessage(copy, m));
    copy.set_diff("changed");
    CHECK(m.diff() != "changed");
    copy.Clear();
    CHECK(sameMessage(copy, empty));
    // ParseFromString replaces, never merges.
    Instruction a;
    a.set_old_num(9);
    a.set_diff("old");
    CHECK(a.ParseFromString(std::string("\x18\x01", 2)));
    CHECK(!a.has_old_num() && !a.has_diff() && a.new_num() == 1);
    std::string out = "stale";
    CHECK(a.SerializeToString(&out) && out == std::string("\x18\x01", 2));
    CHECK(a.ParseFromArray(nullptr, 0) && !a.has_new_num() && a.SerializeAsString().empty());
    a.set_new_num(7);
    CHECK(!a.ParseFromArray(nullptr, 4) && !a.has_new_num() && a.SerializeAsString().empty());
}

// Every prefix of every message is either a whole message or refused, never read past.
void every_prefix_is_taken_or_refused() {
    Rng r{3};
    for (int i = 0; i < 200; ++i) {
        const std::string whole = moshInstruction(r).SerializeAsString();
        for (std::size_t n = 0; n < whole.size(); ++n) {
            Instruction m;
            const bool took = parse(whole.substr(0, n), m);
            if (took)  // a prefix that ends on a field boundary is a message of the fields before it
                CHECK(whole.compare(0, n, m.SerializeAsString()) == 0);
        }
    }
}

// A length past the end, at every length of every bytes field, and lengths far past any input, are refused.
void oversized_lengths_are_refused() {
    Rng r{4};
    for (int i = 0; i < 100; ++i) {
        Instruction m = moshInstruction(r);
        for (int field : {6, 7, 11}) {
            const std::string body = field == 6 ? m.diff() : field == 7 ? m.chaff() : std::string("xyz");
            for (std::uint64_t extra : {1ull, 2ull, 1000ull, 1ull << 20, (1ull << 31) - 1, 1ull << 31, 1ull << 40}) {
                std::string bytes;
                bytes += static_cast<char>((field << 3) | 2);
                std::uint64_t length = body.size() + extra;
                while (length >= 0x80) {
                    bytes += static_cast<char>((length & 0x7F) | 0x80);
                    length >>= 7;
                }
                bytes += static_cast<char>(length);
                bytes += body;
                Instruction out;
                CHECK(!parse(bytes, out));
                CHECK(!parse(m.SerializeAsString() + bytes, out));
            }
        }
    }
    // Groups nested past protobuf's limit, and long runs of continuation bytes.
    std::string deep;
    for (int i = 0; i < 5000; ++i)
        deep += '\x63';
    Instruction out;
    CHECK(!parse(deep, out));
    CHECK(!parse(std::string(100000, '\xff'), out));
    CHECK(!parse(std::string("\x18") + std::string(100000, '\x80'), out));
}

// Noise and mutations from fixed seeds: the codec takes or refuses each without reading past its end, and what it
// takes it writes back to bytes that read the same.
void noise_never_reads_past_the_end() {
    Rng r{5};
    std::vector<std::string> seeds;
    for (const Case& c : corpus())
        if (c.ok && c.input.size() < 4096)
            seeds.push_back(c.input);
    for (int i = 0; i < 20000; ++i) {
        std::string bytes;
        if (r.below(2) == 0 && !seeds.empty()) {
            bytes = seeds[r.below(seeds.size())];
            for (int e = 0, edits = 1 + static_cast<int>(r.below(6)); e < edits; ++e) {
                const std::size_t at = bytes.empty() ? 0 : r.below(bytes.size());
                switch (r.below(4)) {
                case 0: if (!bytes.empty()) bytes[at] = static_cast<char>(r.below(256)); break;
                case 1: bytes.insert(at, 1, static_cast<char>(r.below(256))); break;
                case 2: if (!bytes.empty()) bytes.erase(at, 1); break;
                default: bytes.resize(r.below(bytes.size() + 1)); break;
                }
            }
        } else {
            bytes.resize(r.below(64));
            for (auto& c : bytes)
                c = static_cast<char>(r.below(256));
        }
        Instruction m;
        if (parse(bytes, m)) {
            Instruction again;
            CHECK(parse(m.SerializeAsString(), again));
            CHECK(sameMessage(m, again));
        }
    }
}

// mosh's own path, old wire against new: protobuf's bytes, compressed and fragmented as a window or server from before
// the change sends them, reassemble here to protobuf's fields; and what mosh's fragmenter sends from this codec is,
// once uncompressed, protobuf's bytes.
void mosh_reads_and_writes_the_old_wire() {
    std::uint64_t id = 100;
    for (const Case& c : corpus()) {
        if (c.name.rfind("encode_", 0) != 0)
            continue;
        // Old to new: the bytes as an older end sends them, split at a small MTU to force several fragments.
        const std::string payload = Network::get_compressor().compress_str(c.input);
        Network::FragmentAssembly assembly;
        const std::size_t mtu = 40;
        bool complete = false;
        std::uint16_t num = 0;
        for (std::size_t at = 0; at < payload.size() || num == 0; at += mtu) {
            const bool last = at + mtu >= payload.size();
            Network::Fragment fragment(id, num++, last, payload.substr(at, mtu));
            Network::Fragment wire(fragment.tostring());  // through the fragment's own wire form
            complete = assembly.add_fragment(wire);
            if (last)
                break;
        }
        ++id;
        CHECK(complete);
        if (complete) {
            const Instruction got = assembly.get_assembly();
            CHECK(sameFields(got, c.fields));
        }
        // New to old: what this codec hands mosh's fragmenter is protobuf's bytes.
        Network::Fragmenter fragmenter;
        const auto fragments = fragmenter.make_fragments(build(c.fields), 60 + Network::Fragment::frag_header_len);
        std::string joined;
        for (const auto& f : fragments)
            joined += f.contents;
        CHECK(!fragments.empty() && fragments.back().final);
        CHECK(Network::get_compressor().uncompress_str(joined) == c.input);
    }
}

struct Named {
    const char* name;
    void (*fn)();
};

const Named kCases[] = {
    {"corpus_decodes_as_protobuf", corpus_decodes_as_protobuf},
    {"corpus_encodes_as_protobuf", corpus_encodes_as_protobuf},
    {"round_trip_is_stable", round_trip_is_stable},
    {"copy_clear_and_defaults", copy_clear_and_defaults},
    {"every_prefix_is_taken_or_refused", every_prefix_is_taken_or_refused},
    {"oversized_lengths_are_refused", oversized_lengths_are_refused},
    {"noise_never_reads_past_the_end", noise_never_reads_past_the_end},
    {"mosh_reads_and_writes_the_old_wire", mosh_reads_and_writes_the_old_wire},
};

}  // namespace

int main(int argc, char** argv) {
    std::size_t ran = 0;
    for (const Named& c : kCases) {
        if (argc == 2 && std::strcmp(argv[1], c.name) != 0)
            continue;
        const int before = failures;
        c.fn();
        std::printf("%s %s\n", failures == before ? "ok  " : "FAIL", c.name);
        ++ran;
    }
    if (ran == 0) {
        std::fprintf(stderr, "instruction_unit: no case named %s\n", argc == 2 ? argv[1] : "");
        return 2;
    }
    return failures == 0 ? 0 : 1;
}
