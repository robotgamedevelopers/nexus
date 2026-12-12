#pragma once
// The input of the journal's fuzz target (journal_fuzz.cpp), shared with the program that writes its seed corpus
// (journal_fuzz_seeds.cpp), so a seed is always in the form the target reads.
//
// One input is the store directory a crash, a damaged disk or a bad restore could leave:
//   u8 flags, then, with kSnapshot, u32 n (little-endian) and n bytes of the snapshot file (fewer when the input ends
//   first), then the rest of the input is the log file.
// The flags:
//   kSnapshot   a snapshot file is there
//   kNoLog      no log file (with a snapshot: a disk fault open must refuse)
//   kFixRecords before the run, each record header in the log gets the checksum of its bytes, and a length past the end
//               is brought within it, so the fuzzer reaches what lies past the checksum (numbering, gaps, a snapshot's
//               cover, whole records after damage) and not only the checksum's refusal
//   kFixSnapshot before the run, the snapshot gets its magic, format, length and checksum
//   kRenumber   with kFixRecords, the records are numbered one after another from the input's own first number
//   kLeftovers  snapshot.tmp and log.new are there too (a compaction that stopped)

#include <cstdint>

namespace nexus::store::fuzz {

constexpr std::uint8_t kSnapshot = 1;
constexpr std::uint8_t kNoLog = 2;
constexpr std::uint8_t kFixRecords = 4;
constexpr std::uint8_t kFixSnapshot = 8;
constexpr std::uint8_t kRenumber = 16;
constexpr std::uint8_t kLeftovers = 32;

constexpr const char* kDir = "store";

} // namespace nexus::store::fuzz
