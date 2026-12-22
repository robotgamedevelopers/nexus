#pragma once
// The bus secret scanner's two searches, named so a test can hold them against the quadratic versions they
// replaced (fable H17): the differential test checks they find exactly the same spans.
#include "traits.h"

#include <string_view>
#include <vector>

namespace nexus::app::bus::detail {

void scan_prefix(std::string_view text, std::string_view prefix, std::string_view rule, std::size_t min_tail,
                 bool (*pred)(char), std::vector<ScanFinding>& out);
void scan_pem_keys(std::string_view text, std::vector<ScanFinding>& out);

} // namespace nexus::app::bus::detail
