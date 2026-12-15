// The exception thrown when a state or actions diff cannot be applied (malformed bytes, or a diff that does not start
// from the state it is applied to). mosh authenticates every packet, so this is a bug in the sender, never noise on
// the wire; the receiver reports it with this message and changes nothing.

#pragma once

#include <stdexcept>

namespace nexus::sync {

struct BadDiff : std::runtime_error {
    using std::runtime_error::runtime_error;
};

} // namespace nexus::sync
