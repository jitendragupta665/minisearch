// One shard: a set of immutable segments plus a write buffer.
//
// Concurrency model (the same idea Lucene uses for near-real-time search):
//  - Writers add documents to an in-memory buffer under a mutex.
//  - refresh() turns the buffer into a new immutable Segment and publishes a
//    new Snapshot by swapping one shared_ptr.
//  - Readers grab the current Snapshot (a shared_ptr copy) and search it with
//    no locks; a snapshot never changes after it is published, so a slow
//    query keeps seeing a consistent index while writes continue.
//  - Deletes and updates do not touch segments. They copy the affected
//    segment's "deleted" bitmap (copy-on-write) inside the next snapshot.
#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "minisearch/segment.hpp"

namespace minisearch {

struct SegmentView {
    std::shared_ptr<const Segment> seg;
    std::shared_ptr<const std::vector<bool>> deleted;  // by local doc number
};

struct Snapshot {
    std::vector<SegmentView> segments;
    uint64_t live_docs = 0;
    uint64_t live_len = 0;  // total tokens in live docs (for BM25 avgdl)
};

class Shard {
public:
    Shard();

    // Insert or replace the document with this id. Visible after refresh().
    void upsert(const DocInput& doc);
    // Delete by id. Visible after refresh(). Returns false if unknown.
    bool remove(uint64_t id);
    // Publish buffered changes to readers.
    void refresh();

    std::shared_ptr<const Snapshot> snapshot() const;

    size_t buffered() const;

private:
    void mark_deleted_locked(uint64_t id);

    mutable std::mutex mu_;
    std::vector<DocInput> buffer_;
    std::unordered_map<uint64_t, size_t> buffer_pos_;       // id -> index in buffer_
    struct Loc { size_t seg; uint32_t local; };
    std::unordered_map<uint64_t, Loc> where_;               // id -> flushed location
    std::vector<SegmentView> pending_;                      // next snapshot's segments
    uint64_t pending_live_ = 0, pending_len_ = 0;

    mutable std::mutex snap_mu_;                            // guards current_
    std::shared_ptr<const Snapshot> current_;
};

}  // namespace minisearch
