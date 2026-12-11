// Whether Go's regexp (RE2) would compile the pattern. Empty means it compiles.
// Nothing is executed: this is a syntax check, not a matcher.
#pragma once

#include <string>
#include <string_view>

namespace nexus::schemacheck {

std::string re2Refusal(std::string_view pattern);

}  // namespace nexus::schemacheck
