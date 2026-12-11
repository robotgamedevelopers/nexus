// mosh's Instruction message in protobuf's wire format, by hand (transportinstruction.pb.h says what it takes and
// refuses, and why it matches protobuf's runtime byte for byte).

#include "transportinstruction.pb.h"

namespace TransportBuffers {

namespace {

enum Wire : std::uint32_t { kVarint = 0, kFixed64 = 1, kBytes = 2, kStartGroup = 3, kEndGroup = 4, kFixed32 = 5 };

// protobuf's recursion limit, which bounds groups nested in unknown fields.
constexpr int kGroupDepth = 100;

void putVarint(std::string& out, std::uint64_t value) {
    while (value >= 0x80) {
        out += static_cast<char>((value & 0x7F) | 0x80);
        value >>= 7;
    }
    out += static_cast<char>(value);
}

void putTag(std::string& out, std::uint32_t field, std::uint32_t wire) {
    putVarint(out, (static_cast<std::uint64_t>(field) << 3) | wire);
}

void putBytes(std::string& out, std::uint32_t field, const std::string& bytes) {
    putTag(out, field, kBytes);
    putVarint(out, bytes.size());
    out += bytes;
}

// A cursor over the input that never moves past its end.
class Reader {
public:
    Reader(const unsigned char* begin, const unsigned char* end) : at_(begin), end_(end) {}

    bool done() const { return at_ == end_; }

    // A varint of up to 10 bytes, its bits past 64 dropped, as protobuf reads a value.
    bool varint(std::uint64_t& value) {
        value = 0;
        for (int i = 0; i < 10; ++i) {
            if (at_ == end_)
                return false;
            const std::uint64_t byte = *at_++;
            value |= (byte & 0x7F) << (7 * i);  // the tenth byte's bits past 64 shift out
            if ((byte & 0x80) == 0)
                return true;
        }
        return false;
    }

    // A tag: a varint of up to 5 bytes, kept to its low 32 bits, as protobuf reads one.
    bool tag(std::uint32_t& value) {
        std::uint64_t wide = 0;
        for (int i = 0; i < 5; ++i) {
            if (at_ == end_)
                return false;
            const std::uint64_t byte = *at_++;
            wide |= (byte & 0x7F) << (7 * i);
            if ((byte & 0x80) == 0) {
                value = static_cast<std::uint32_t>(wide);
                return true;
            }
        }
        return false;
    }

    // A length: up to 5 bytes and below 2^31, as protobuf reads a size, then that many bytes, all inside the input.
    bool bytes(std::string& out) {
        std::uint64_t size = 0;
        for (int i = 0;; ++i) {
            if (at_ == end_)
                return false;
            const std::uint64_t byte = *at_++;
            if (i == 4 && byte >= 8)
                return false;
            size |= (byte & 0x7F) << (7 * i);
            if ((byte & 0x80) == 0)
                break;
        }
        // protobuf also refuses a size within 16 bytes of 2^31 (its parser's slop), whatever the input holds.
        if (size > 0x7FFFFFFFu - 16 || size > static_cast<std::uint64_t>(end_ - at_))
            return false;
        out.assign(reinterpret_cast<const char*>(at_), static_cast<std::size_t>(size));
        at_ += size;
        return true;
    }

    bool fixed(std::size_t size, std::string& out) {
        if (size > static_cast<std::size_t>(end_ - at_))
            return false;
        out.append(reinterpret_cast<const char*>(at_), size);
        at_ += size;
        return true;
    }

private:
    const unsigned char* at_;
    const unsigned char* end_;
};

// One unknown field whose tag has been read, appended to `out` as protobuf writes it back: the tag and any varint or
// length minimal, fixed-width values and bytes as they came, a group's fields each the same way. False when it is
// malformed. An end of group is not a field: the caller handles it.
bool copyUnknown(Reader& in, std::uint32_t field, std::uint32_t wire, int depth, std::string& out) {
    switch (wire) {
    case kVarint: {
        std::uint64_t value = 0;
        if (!in.varint(value))
            return false;
        putTag(out, field, wire);
        putVarint(out, value);
        return true;
    }
    case kFixed64:
    case kFixed32:
        putTag(out, field, wire);
        return in.fixed(wire == kFixed64 ? 8 : 4, out);
    case kBytes: {
        std::string bytes;
        if (!in.bytes(bytes))
            return false;
        putBytes(out, field, bytes);
        return true;
    }
    case kStartGroup: {
        if (depth <= 0)
            return false;
        putTag(out, field, wire);
        for (;;) {
            std::uint32_t tag = 0;
            if (!in.tag(tag))
                return false;  // the input ended inside the group
            const std::uint32_t inner = tag >> 3;
            const std::uint32_t innerWire = tag & 7;
            if (inner == 0)
                return false;
            if (innerWire == kEndGroup) {
                if (inner != field)
                    return false;
                putTag(out, field, kEndGroup);
                return true;
            }
            if (!copyUnknown(in, inner, innerWire, depth - 1, out))
                return false;
        }
    }
    default:  // an end of group with none open, or wire type 6 or 7
        return false;
    }
}

}  // namespace

void Instruction::Clear() {
    *this = Instruction();
}

bool Instruction::ParseFromString(const std::string& bytes) {
    return ParseFromArray(bytes.data(), bytes.size());
}

bool Instruction::ParseFromArray(const void* data, std::size_t size) {
    Clear();
    if (size > 0 && data == nullptr)
        return false;
    const auto* begin = static_cast<const unsigned char*>(data);
    Reader in(begin, begin + size);
    while (!in.done()) {
        std::uint32_t tag = 0;
        if (!in.tag(tag)) {
            Clear();
            return false;
        }
        const std::uint32_t field = tag >> 3;
        const std::uint32_t wire = tag & 7;
        bool ok = field != 0;
        if (ok && wire == kVarint && field >= 1 && field <= 5) {
            std::uint64_t value = 0;
            ok = in.varint(value);
            if (ok) {
                switch (field) {
                case 1: set_protocol_version(static_cast<std::uint32_t>(value)); break;
                case 2: set_old_num(value); break;
                case 3: set_new_num(value); break;
                case 4: set_ack_num(value); break;
                default: set_throwaway_num(value); break;
                }
            }
        } else if (ok && wire == kBytes && (field == 6 || field == 7)) {
            std::string value;
            ok = in.bytes(value);
            if (ok) {
                if (field == 6)
                    set_diff(std::move(value));
                else
                    set_chaff(std::move(value));
            }
        } else if (ok) {
            ok = copyUnknown(in, field, wire, kGroupDepth, unknown_);
        }
        if (!ok) {
            Clear();
            return false;
        }
    }
    return true;
}

std::string Instruction::SerializeAsString() const {
    std::string out;
    SerializeToString(&out);
    return out;
}

bool Instruction::SerializeToString(std::string* out) const {
    out->clear();
    const std::uint64_t numbers[] = {protocol_version_, old_num_, new_num_, ack_num_, throwaway_num_};
    for (std::uint32_t i = 0; i < 5; ++i) {
        if ((present_ & (1u << i)) != 0) {
            putTag(*out, i + 1, kVarint);
            putVarint(*out, numbers[i]);
        }
    }
    if (has_diff())
        putBytes(*out, 6, diff_);
    if (has_chaff())
        putBytes(*out, 7, chaff_);
    *out += unknown_;
    return true;
}

}  // namespace TransportBuffers
