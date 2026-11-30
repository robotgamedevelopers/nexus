#include "sync/folds.h"

#include <algorithm>

namespace nexus::sync {

void FoldTable::set(std::uint64_t index, bool collapsed) {
    auto it = std::lower_bound(folds_.begin(), folds_.end(), index,
        [](const Fold& f, std::uint64_t i) { return f.index < i; });
    if (it != folds_.end() && it->index == index) {
        it->collapsed = collapsed;
        return;
    }
    folds_.insert(it, Fold{index, collapsed});
    if (folds_.size() > cap_) folds_.erase(folds_.begin());
}

bool FoldView::collapsed(std::uint64_t key, bool byDefault) const {
    if (const auto it = pending_.find(key); it != pending_.end()) return it->second.collapsed;
    if (const auto it = server_.find(key); it != server_.end()) return it->second;
    if (const auto it = local_.find(key); it != local_.end()) return it->second;
    return byDefault;
}

void FoldView::choose(std::uint64_t key, bool collapsed, std::uint64_t action) {
    if (action == 0 || (key & kLocalKey)) {
        pending_.erase(key);
        local_[key] = collapsed;
        return;
    }
    pending_[key] = Pending{collapsed, action};
}

void FoldView::server(const std::vector<Fold>& folds, std::uint64_t nextAction) {
    server_.clear();
    for (const auto& f : folds) server_[f.index] = f.collapsed;
    if (dropEarly) {
        pending_.clear();
        return;
    }
    std::erase_if(pending_, [&](const auto& p) { return p.second.action < nextAction; });
}

void FoldView::clear() {
    pending_.clear();
    server_.clear();
    local_.clear();
}

} // namespace nexus::sync
