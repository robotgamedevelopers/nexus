#pragma once

#include "memory.hpp"

#include <functional>
#include <ostream>
#include <string>
#include <vector>

namespace cairn {

std::string mask_code(std::string_view s);
std::string mask_spans(std::string_view ln);
bool link_target(std::string_view dest, std::string& out);
bool named_stem(std::string_view hay, std::string_view stem);

int run_verify(const Roots& r, const std::string& links,
               const std::vector<std::string>& coverage,
               const std::vector<std::string>& front,
               const std::vector<std::string>& exempt,
               int fail_max,
               const std::function<int(const std::string&)>& refuse_fn,
               const std::function<int(const MemoryError&)>& fail_fn,
               std::ostream& stdout_os, std::ostream& stderr_os);

}  // namespace cairn
