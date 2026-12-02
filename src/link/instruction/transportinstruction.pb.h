// mosh's Instruction message, written by hand: the one message mosh's transport sends (mosh-1.4.0,
// src/protobufs/transportinstruction.proto), in place of the code protoc generates and the protobuf library it calls.
// mosh's sources include this file by the name protoc gives it and are compiled unmodified (cmake/mosh.cmake); they
// use only what is here: the seven fields' getters and setters, copying, ParseFromString and SerializeAsString.
//
//   message Instruction {                      (proto2, package TransportBuffers)
//     optional uint32 protocol_version = 1;
//     optional uint64 old_num = 2;
//     optional uint64 new_num = 3;
//     optional uint64 ack_num = 4;
//     optional uint64 throwaway_num = 5;
//     optional bytes diff = 6;
//     optional bytes chaff = 7;
//   }
//
// The bytes are protobuf's wire format exactly, so a window and a server of either side of this change link to each
// other: the fields present are written in field order, each scalar as a minimal varint and each bytes field as a
// minimal length and its bytes, then any unknown fields that were read, as protobuf writes them back. Reading takes
// what protobuf's runtime takes and refuses what it refuses (tests/link/fixtures/instruction/corpus.txt, made by
// protobuf 36.2, holds both to the same answers): fields in any order, the last of a repeated one winning, non-minimal
// varints, a uint32 field keeping the low 32 bits of its varint, and unknown fields of every wire type (groups nested
// up to protobuf's limit of 100) kept and written back after the known ones; a known field number with another wire
// type is unknown, as in protobuf. It refuses field number 0, wire types 6 and 7, an end of group with no group open
// or with another field's number, a group not closed, a varint longer than 10 bytes, a tag longer than 5, a length
// longer than 5 bytes or of 2^31 or more, and anything that runs past the end. It never reads outside the input.
//
// A refused input leaves the message empty (protobuf leaves it partly read); mosh stops on a refused one either way
// (transportfragment.cc fatal_assert), and only authenticated packets reach it.

#pragma once

#include <cstddef>
#include <cstdint>
// Not used here: mosh's transportfragment.cc calls memcpy with no include of its own, and had it through protobuf's
// generated header. Without it libstdc++ (Linux) does not compile mosh unmodified; libc++ (macOS) brought it anyway.
#include <cstring>
#include <string>
#include <utility>

namespace TransportBuffers {

class Instruction {
public:
    bool has_protocol_version() const { return (present_ & kProtocolVersion) != 0; }
    std::uint32_t protocol_version() const { return protocol_version_; }
    void set_protocol_version(std::uint32_t value) {
        protocol_version_ = value;
        present_ |= kProtocolVersion;
    }

    bool has_old_num() const { return (present_ & kOldNum) != 0; }
    std::uint64_t old_num() const { return old_num_; }
    void set_old_num(std::uint64_t value) {
        old_num_ = value;
        present_ |= kOldNum;
    }

    bool has_new_num() const { return (present_ & kNewNum) != 0; }
    std::uint64_t new_num() const { return new_num_; }
    void set_new_num(std::uint64_t value) {
        new_num_ = value;
        present_ |= kNewNum;
    }

    bool has_ack_num() const { return (present_ & kAckNum) != 0; }
    std::uint64_t ack_num() const { return ack_num_; }
    void set_ack_num(std::uint64_t value) {
        ack_num_ = value;
        present_ |= kAckNum;
    }

    bool has_throwaway_num() const { return (present_ & kThrowawayNum) != 0; }
    std::uint64_t throwaway_num() const { return throwaway_num_; }
    void set_throwaway_num(std::uint64_t value) {
        throwaway_num_ = value;
        present_ |= kThrowawayNum;
    }

    bool has_diff() const { return (present_ & kDiff) != 0; }
    const std::string& diff() const { return diff_; }
    void set_diff(std::string value) {
        diff_ = std::move(value);
        present_ |= kDiff;
    }

    bool has_chaff() const { return (present_ & kChaff) != 0; }
    const std::string& chaff() const { return chaff_; }
    void set_chaff(std::string value) {
        chaff_ = std::move(value);
        present_ |= kChaff;
    }

    // The fields read that this message does not know, in protobuf's encoding, written back after the known ones.
    const std::string& unknown_fields() const { return unknown_; }

    void Clear();
    // Reads `bytes` in place of what the message held. False, and the message empty, when protobuf would refuse it.
    bool ParseFromString(const std::string& bytes);
    bool ParseFromArray(const void* data, std::size_t size);
    std::string SerializeAsString() const;
    bool SerializeToString(std::string* out) const;

private:
    enum : std::uint8_t {
        kProtocolVersion = 1 << 0,
        kOldNum = 1 << 1,
        kNewNum = 1 << 2,
        kAckNum = 1 << 3,
        kThrowawayNum = 1 << 4,
        kDiff = 1 << 5,
        kChaff = 1 << 6,
    };

    std::uint8_t present_ = 0;
    std::uint32_t protocol_version_ = 0;
    std::uint64_t old_num_ = 0;
    std::uint64_t new_num_ = 0;
    std::uint64_t ack_num_ = 0;
    std::uint64_t throwaway_num_ = 0;
    std::string diff_;
    std::string chaff_;
    std::string unknown_;
};

}  // namespace TransportBuffers
