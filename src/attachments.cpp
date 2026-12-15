#include "attachments.h"

#include <algorithm>
#include <utility>

namespace nexus {

std::uint64_t PromptAttachments::begin(std::size_t tab, std::string name, std::size_t reserve,
                                       std::string overBudget) {
    if (locked_) return 0;
    Attachment a;
    a.id = next_++;
    a.tab = tab;
    a.name = std::move(name);
    const std::size_t staging = staged();
    if (staging > budget_ || reserve > budget_ - staging) {
        a.state = AttachmentState::Failed;
        a.error = std::move(overBudget);
    } else {
        reserved_[a.id] = reserve;
    }
    list_.push_back(std::move(a));
    return list_.back().id;
}

namespace {
Attachment* loading(std::vector<Attachment>& list, std::uint64_t id) {
    const auto it = std::find_if(list.begin(), list.end(), [&](const Attachment& a) { return a.id == id; });
    return it != list.end() && it->state == AttachmentState::Loading ? &*it : nullptr;
}
}  // namespace

bool PromptAttachments::finish(std::uint64_t id, std::shared_ptr<const std::string> bytes) {
    release(id);
    Attachment* a = locked_ || !bytes ? nullptr : loading(list_, id);
    if (a == nullptr) return false;
    a->state = AttachmentState::Ready;
    a->bytes = std::move(bytes);
    return true;
}

bool PromptAttachments::fail(std::uint64_t id, std::string why) {
    release(id);
    Attachment* a = locked_ ? nullptr : loading(list_, id);
    if (a == nullptr) return false;
    a->state = AttachmentState::Failed;
    a->error = std::move(why);
    return true;
}

bool PromptAttachments::remove(std::uint64_t id) {
    return std::erase_if(list_, [&](const Attachment& a) { return a.id == id; }) != 0;
}

namespace {
std::size_t saturatingAdd(std::size_t a, std::size_t b) {
    const std::size_t max = std::numeric_limits<std::size_t>::max();
    return a > max - b ? max : a + b;
}
}  // namespace

std::vector<Attachment> PromptAttachments::take(std::size_t tab) {
    std::vector<Attachment> taken, kept;
    for (auto& a : list_)
        (a.tab == tab && a.state == AttachmentState::Ready ? taken : kept).push_back(std::move(a));
    list_ = std::move(kept);
    for (const auto& a : taken)
        if (a.bytes) uploading_ = saturatingAdd(uploading_, a.bytes->size());
    return taken;
}

void PromptAttachments::uploaded(const std::vector<Attachment>& sent) {
    for (const auto& a : sent)
        if (a.bytes) uploading_ -= std::min(uploading_, a.bytes->size());
}

void PromptAttachments::restore(std::vector<Attachment> sent) {
    uploaded(sent);
    for (auto& a : sent) {
        if (a.state != AttachmentState::Ready || find(a.id) != nullptr) continue;
        const auto at = std::find_if(list_.begin(), list_.end(), [&](const Attachment& b) { return b.id > a.id; });
        list_.insert(at, std::move(a));
    }
}

std::size_t PromptAttachments::lock() {
    locked_ = true;
    return std::erase_if(list_, [](const Attachment& a) { return a.state == AttachmentState::Loading; });
}

std::vector<const Attachment*> PromptAttachments::of(std::size_t tab) const {
    std::vector<const Attachment*> out;
    for (const auto& a : list_)
        if (a.tab == tab) out.push_back(&a);
    return out;
}

bool PromptAttachments::readyIn(std::size_t tab) const {
    return std::any_of(list_.begin(), list_.end(),
        [&](const Attachment& a) { return a.tab == tab && a.state == AttachmentState::Ready; });
}

std::size_t PromptAttachments::bytesHeld() const {
    std::size_t total = 0;
    for (const auto& a : list_)
        if (a.bytes) total = saturatingAdd(total, a.bytes->size());
    return total;
}

std::size_t PromptAttachments::staged() const {
    std::size_t total = saturatingAdd(bytesHeld(), uploading_);
    for (const auto& [id, bytes] : reserved_) total = saturatingAdd(total, bytes);
    return total;
}

bool PromptAttachments::isLoading(std::uint64_t id) const {
    const Attachment* a = find(id);
    return a != nullptr && a->state == AttachmentState::Loading;
}

const Attachment* PromptAttachments::find(std::uint64_t id) const {
    const auto it = std::find_if(list_.begin(), list_.end(), [&](const Attachment& a) { return a.id == id; });
    return it != list_.end() ? &*it : nullptr;
}

}  // namespace nexus
