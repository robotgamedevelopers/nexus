// The window's sign-in notices (sign_in_notices.h; models/SignInNotice.tla).

#include "sign_in_notices.h"

#include <iterator>
#include <utility>

namespace nexus::app::signin {

void SignInNotices::put(std::uint64_t session, std::string text, SignInNoticeKind kind) {
    if (text.empty()) {
        shown.erase(session);
        return;
    }
    shown[session] = SignInNotice{std::move(text), kind};
}

void SignInNotices::sweep(const std::function<bool(std::uint64_t)>& running) {
    for (auto it = shown.begin(); it != shown.end();)
        it = it->second.kind == SignInNoticeKind::Progress && !running(it->first) ? shown.erase(it) : std::next(it);
}

std::string_view SignInNotices::text(std::uint64_t session) const {
    const auto* notice = find(session);
    return notice ? std::string_view(notice->text) : std::string_view{};
}

const SignInNotice* SignInNotices::find(std::uint64_t session) const {
    const auto it = shown.find(session);
    return it == shown.end() ? nullptr : &it->second;
}

} // namespace nexus::app::signin
