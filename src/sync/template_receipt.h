// Private server-to-window framing inside a numbered client call. Keep the stamp byte-for-byte.
// The receiving window checks the entire inner document with parseTemplate before recording it.
#pragma once

#include <string>
#include <string_view>

namespace nexus::sync {

inline constexpr std::string_view kTemplateReceipt = R"({"verb":"remember_template","stamp":)";

inline std::string templateReceipt(const std::string& stamp) {
    return std::string(kTemplateReceipt) + stamp + "}";
}

inline bool receiptStamp(std::string_view request, std::string& stamp) {
    if (!request.starts_with(kTemplateReceipt) || request.back() != '}') return false;
    request.remove_prefix(kTemplateReceipt.size());
    request.remove_suffix(1);
    stamp.assign(request);
    return true;
}

} // namespace nexus::sync
