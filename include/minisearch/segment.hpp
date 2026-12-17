// An immutable index segment.
//
// New documents first go into a mutable in-memory buffer; when the buffer
// is flushed it becomes a Segment that never changes again. Readers can
// therefore search a segment with no locks. Deletes are recorded as
// tombstones (a set of deleted doc ids) kept outside the segment.
#pragma once

#include <cmath>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "minisearch/varbyte.hpp"

namespace minisearch {

std::vector<std::string> tokenize(const std::string& text);

struct DocInput {
    uint64_t id;          // external, globally unique document id
    std::string text;
};

class Segment {
public:
    explicit Segment(const std::vector<DocInput>& docs);

    // Local doc numbers are 0..num_docs()-1, in insertion order.
    size_t num_docs() const { return ext_ids_.size(); }
    uint64_t ext_id(uint32_t local) const { return ext_ids_[local]; }
    uint32_t doc_len(uint32_t local) const { return doc_lens_[local]; }
    uint64_t total_len() const { return total_len_; }

    const PostingList* postings(const std::string& term) const {
        auto it = index_.find(term);
        return it == index_.end() ? nullptr : &it->second;
    }

    size_t posting_bytes() const;

private:
    std::unordered_map<std::string, PostingList> index_;
    std::vector<uint64_t> ext_ids_;
    std::vector<uint32_t> doc_lens_;
    uint64_t total_len_ = 0;
};

}  // namespace minisearch
