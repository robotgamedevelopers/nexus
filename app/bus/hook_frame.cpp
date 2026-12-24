#include "hook_frame.h"

#include <algorithm>
#include <array>

namespace nexus::app::bus {

namespace {

constexpr std::size_t kBodyField = 4;
// The envelope's fields before the body (v1 kLimits): the ids are stream ids, and the outside bus can name non-AI
// publishers longer than an AI name may be, so the sender and the subject take a driver line each.
constexpr std::array<std::size_t, kBodyField> kLimits{kHookIdBytes, kHookLineBytes, kHookIdBytes, kHookLineBytes};
constexpr std::size_t kSenderField = 1;

}  // namespace

bool hook_stream_id(std::string_view s) {
    const std::size_t dash = s.find('-');
    return dash != std::string_view::npos && dash > 0 && dash + 1 < s.size() &&
           s.find_first_not_of("0123456789") == dash &&
           s.find_first_not_of("0123456789", dash + 1) == std::string_view::npos;
}

bool hook_envelope_sender(std::string_view s) {
    return !s.empty() &&
           s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-/") ==
               std::string_view::npos;
}

void HookFrame::reset() {
    msg_ = HookDelivery{};
    ended_ = escaped_ = invalid_ = false;
    field_ = 0;
}

HookFrame::Fed HookFrame::feed(std::string_view bytes) {
    if (invalid_) return Fed::Invalid;
    const std::array<std::string*, kBodyField> fields{&msg_.id, &msg_.from, &msg_.reply_to, &msg_.subject};
    auto refuse = [this] {
        invalid_ = true;
        return Fed::Invalid;
    };
    while (!bytes.empty()) {
        if (ended_) return refuse();
        const bool body = field_ == kBodyField;
        std::string& out = body ? msg_.body : *fields[field_];
        if (escaped_) {
            // Bus names hold no escapes; an escape is one byte of its field, counted against the bound.
            if (field_ == kSenderField || (!body && out.size() == kLimits[field_])) return refuse();
            char c = 0;
            switch (bytes.front()) {
                case 't': c = '\t'; break;
                case 'n': c = '\n'; break;
                case 'r': c = '\r'; break;
                case '\\': c = '\\'; break;
                default: return refuse();
            }
            out.push_back(c);
            escaped_ = false;
            bytes.remove_prefix(1);
            continue;
        }
        const std::size_t n = std::min(bytes.find_first_of("\\\t\r\n"), bytes.size());
        if (!body && n > kLimits[field_] - out.size()) return refuse();
        out.append(bytes.substr(0, n));
        bytes.remove_prefix(n);
        if (bytes.empty()) break;
        switch (bytes.front()) {
            case '\\': escaped_ = true; break;
            case '\t':
                if (body) return refuse();
                ++field_;
                break;
            case '\n':
                if (!body || !hook_stream_id(msg_.id) || !hook_envelope_sender(msg_.from) ||
                    (msg_.reply_to != "-" && !hook_stream_id(msg_.reply_to))) {
                    return refuse();
                }
                if (msg_.reply_to == "-") msg_.reply_to.clear();
                ended_ = true;
                break;
            default: return refuse();  // an unescaped carriage return
        }
        bytes.remove_prefix(1);
    }
    return Fed::Ok;
}

bool decode_hook_delivery(std::string_view bytes, HookDelivery& out) {
    HookFrame frame;
    if (frame.feed(bytes) != HookFrame::Fed::Ok || !frame.ended()) return false;
    out = frame.delivery();
    return true;
}

}  // namespace nexus::app::bus
