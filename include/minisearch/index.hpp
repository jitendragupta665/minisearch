// A document-partitioned, sharded index.
//
// Each document lives in exactly one shard, chosen by hashing its id. A query
// goes to every shard in parallel and the per-shard top-k lists are merged.
//
// Scoring is BM25. BM25 needs corpus statistics (how many documents contain
// a term, how many documents there are, average length). Each shard only
// sees its own slice, so per-shard statistics differ and scores from
// different shards would not be comparable. search() therefore runs in two
// phases: first gather the statistics from all shards and add them up, then
// score every shard with the same global numbers.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "minisearch/shard.hpp"

namespace minisearch {

enum class Mode { And, Or };

struct Hit {
    uint64_t id;
    double score;
};

struct SearchStats {
    uint64_t candidates = 0;  // documents scored
};

class Index {
public:
    explicit Index(size_t num_shards);

    void upsert(const DocInput& doc);
    bool remove(uint64_t id);
    void refresh();  // publish all buffered changes on every shard

    std::vector<Hit> search(const std::string& query, size_t k,
                            Mode mode = Mode::And, SearchStats* stats = nullptr) const;

    size_t num_shards() const { return shards_.size(); }
    uint64_t live_docs() const;
    size_t posting_bytes() const;

private:
    Shard& shard_for(uint64_t id) const;
    std::vector<std::unique_ptr<Shard>> shards_;
};

}  // namespace minisearch
