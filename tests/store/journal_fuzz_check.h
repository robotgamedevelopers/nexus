#pragma once
// The checks of the journal's fuzz target (journal_fuzz.cpp), apart from libFuzzer, so that its self-test
// (journal_fuzz_selftest.cpp, a unit test) can run them over the seeds with each Journal::Fault, and the seed program
// (journal_fuzz_seeds.cpp) can write the same seeds the self-test reads.

#include "store/codec.h"
#include "store/journal.h"

#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace nexus::store::fuzz {

// Runs one input (journal_fuzz.h) through Journal::open with `fault`, and through Store::open, and holds each to what
// journal.h says, against a reference reading of the same bytes that shares no code with Journal: empty when every
// check holds, else the first that broke. Store::open (and the reopen checks) only with Fault::None.
std::string check(std::span<const std::uint8_t> input, Journal::Fault fault = Journal::Fault::None);

// Whether Journal::open, with no fault, opens the store directory this input stands for.
bool opens(std::span<const std::uint8_t> input);

// Whether Journal::open, with no fault, opens it with last_seq() at the highest record number, 2^64 - 1.
bool opens_at_max(std::span<const std::uint8_t> input);

// The seed corpus, made from the bytes a real Store wrote: each a name and an input. Exits the process, saying why,
// when the Store does not leave the shapes the seeds need.
std::vector<std::pair<std::string, Bytes>> seeds();

} // namespace nexus::store::fuzz
