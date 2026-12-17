// A Kafka-style update stream, kept as an append-only file.
//
// Producers append records; a consumer reads from its last committed byte
// offset, applies records to the index, refreshes, and only then commits the
// new offset. If the consumer crashes between applying and committing, it
// re-reads those records on restart. That is "at-least-once" delivery, which
// is safe here because every record is idempotent: UPSERT replaces the whole
// document and DELETE of a missing document is a no-op.
//
// Record format, one per line:  U <id> <text>   or   D <id>
#pragma once

#include <cstdint>
#include <string>

#include "minisearch/index.hpp"

namespace minisearch {

class UpdateLog {
public:
    explicit UpdateLog(std::string path) : path_(std::move(path)) {}
    void append_upsert(uint64_t id, const std::string& text);
    void append_delete(uint64_t id);
    const std::string& path() const { return path_; }

private:
    std::string path_;
};

class Consumer {
public:
    // offset_path stores the committed byte offset (like a consumer group).
    Consumer(std::string log_path, std::string offset_path);

    // Apply up to max_records new records, refresh the index, commit.
    // Returns the number of records applied.
    size_t poll(Index& index, size_t max_records);

    uint64_t committed() const { return offset_; }

    // For tests: apply records but "crash" before committing.
    size_t poll_without_commit(Index& index, size_t max_records);

private:
    size_t apply(Index& index, size_t max_records, uint64_t& new_offset);
    void commit(uint64_t offset);

    std::string log_path_, offset_path_;
    uint64_t offset_ = 0;
};

}  // namespace minisearch
