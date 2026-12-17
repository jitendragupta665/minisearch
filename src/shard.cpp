#include "minisearch/shard.hpp"

namespace minisearch {

Shard::Shard() : current_(std::make_shared<Snapshot>()) {}

void Shard::mark_deleted_locked(uint64_t id) {
    auto it = where_.find(id);
    if (it == where_.end()) return;
    SegmentView& v = pending_[it->second.seg];
    // Copy-on-write: readers holding the old bitmap keep seeing it unchanged.
    auto copy = std::make_shared<std::vector<bool>>(*v.deleted);
    (*copy)[it->second.local] = true;
    v.deleted = std::move(copy);
    pending_live_ -= 1;
    pending_len_ -= v.seg->doc_len(it->second.local);
    where_.erase(it);
}

void Shard::upsert(const DocInput& doc) {
    std::lock_guard<std::mutex> g(mu_);
    mark_deleted_locked(doc.id);  // an update hides the old version
    auto b = buffer_pos_.find(doc.id);
    if (b != buffer_pos_.end()) {
        buffer_[b->second] = doc;  // still unflushed: replace in place
    } else {
        buffer_pos_[doc.id] = buffer_.size();
        buffer_.push_back(doc);
    }
}

bool Shard::remove(uint64_t id) {
    std::lock_guard<std::mutex> g(mu_);
    bool found = false;
    auto b = buffer_pos_.find(id);
    if (b != buffer_pos_.end()) {
        // Swap-remove from the buffer and fix the moved element's index.
        size_t i = b->second;
        buffer_pos_.erase(b);
        if (i != buffer_.size() - 1) {
            buffer_[i] = std::move(buffer_.back());
            buffer_pos_[buffer_[i].id] = i;
        }
        buffer_.pop_back();
        found = true;
    }
    if (where_.count(id)) {
        mark_deleted_locked(id);
        found = true;
    }
    return found;
}

void Shard::refresh() {
    std::lock_guard<std::mutex> g(mu_);
    if (!buffer_.empty()) {
        auto seg = std::make_shared<const Segment>(buffer_);
        size_t segno = pending_.size();
        for (uint32_t local = 0; local < seg->num_docs(); ++local) {
            where_[seg->ext_id(local)] = {segno, local};
            pending_len_ += seg->doc_len(local);
        }
        pending_live_ += seg->num_docs();
        pending_.push_back({seg, std::make_shared<const std::vector<bool>>(seg->num_docs(), false)});
        buffer_.clear();
        buffer_pos_.clear();
    }
    auto snap = std::make_shared<Snapshot>();
    snap->segments = pending_;  // copies shared_ptrs only, not data
    snap->live_docs = pending_live_;
    snap->live_len = pending_len_;
    std::lock_guard<std::mutex> s(snap_mu_);
    current_ = std::move(snap);
}

std::shared_ptr<const Snapshot> Shard::snapshot() const {
    std::lock_guard<std::mutex> s(snap_mu_);
    return current_;
}

size_t Shard::buffered() const {
    std::lock_guard<std::mutex> g(mu_);
    return buffer_.size();
}

}  // namespace minisearch
