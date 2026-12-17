# minisearch

A sharded full-text search engine in C++17 with near-real-time updates: the core of what a search and indexing platform does, small enough to read in an evening.

- **Inverted index** with variable-byte compressed, gap-encoded posting lists (37.6 MB of text → 12.5 MB of postings).
- **BM25 ranking**, top-k with a bounded min-heap, AND queries by galloping intersection, OR queries by union.
- **Document-partitioned sharding** with parallel fan-out, and two-phase global statistics so scores are identical whatever the number of shards.
- **Near-real-time updates**: immutable segments, copy-on-write delete bitmaps and lock-free readers over published snapshots (the Lucene model).
- **Kafka-style update stream**: an append-only log with committed consumer offsets and at-least-once, idempotent replay.

## Design

```
  producers ──append──▶ update log (U id text / D id) ──poll──▶ Consumer
                                                                  │ upsert / remove, then refresh, then commit offset
                                                                  ▼
                       ┌───────────────── Index ──────────────────┐
     hash(id) % N ───▶ │  Shard 0      Shard 1   ...   Shard N-1  │
                       │  buffer ─refresh─▶ new immutable Segment │
                       │  Snapshot = [segments + deleted bitmaps] │
                       └──────────────────────────────────────────┘
  query ──▶ phase 1: snapshot every shard, sum document counts, lengths, df
            phase 2: score all shards in parallel with the same global idf/avgdl
            merge the per-shard top-k lists ──▶ results
```

**Why two phases.** BM25's idf depends on how many documents contain a term. A shard that holds a quarter of the corpus sees different counts from its neighbours, so scoring each shard on its own statistics ranks the same document differently depending on where it landed. Summing the statistics first makes the scores identical for any shard count; the tests check this bit for bit against a 1-shard index.

**Why immutable segments.** A refresh turns the write buffer into a new segment and publishes a snapshot by swapping one `shared_ptr`. Readers hold their snapshot for the whole query with no locks, so a slow query never blocks writers and never sees half an update. Deletes and updates copy the affected segment's deleted-bitmap instead of changing the segment.

**Why at-least-once is enough.** The consumer applies records, refreshes, and only then commits the offset (write-then-rename, so a crash never leaves a torn offset file). A crash before the commit replays those records; upsert replaces the whole document and deleting a missing document does nothing, so replay is harmless. A record still being written (no trailing newline) is left for the next poll.

**Deterministic scoring.** AND intersection starts from the shortest posting list, but per-term scores are summed in query-term order. Floating-point addition is not associative, and summing in intersection order made 1-shard and 4-shard rankings differ in the last bits; the tests caught it.

## Results

200,000 synthetic documents (50 words each, Zipf-like over 50,000 terms), one new segment every 20,000 documents, 300 two-term queries, top 10. Measured on a 2-core cloud VM, so more than 2 shards adds no CPU:

| Shards | Index rate (docs/s) | Postings | AND p50 | AND p99 | OR p99 |
| --- | --- | --- | --- | --- | --- |
| 1 | 70,203 | 12.5 MB | 2.71 ms | 7.91 ms | 22.33 ms |
| 2 | 73,135 | 12.5 MB | 1.86 ms | 7.16 ms | 14.78 ms |
| 4 | 78,799 | 12.5 MB | 2.38 ms | 7.76 ms | 14.90 ms |
| 8 | 61,053 | 12.4 MB | 2.12 ms | 5.85 ms | 14.66 ms |

OR queries touch far more documents than AND queries, so they gain most from the second core (p99 22.3 → 14.8 ms).

## Build and test

```
make test        # unit, randomised and concurrency tests
make test-asan   # the same under AddressSanitizer + UBSan
make test-tsan   # the same under ThreadSanitizer
make bench       # the table above
```

The tests include a randomised run of 4,000 upserts, deletes and refreshes checked after every refresh against a brute-force oracle, a 1-shard versus 4-shard identical-ranking check, four reader threads searching while a writer refreshes, and crash-before-commit replay of the update log. All pass clean under AddressSanitizer, UBSan and ThreadSanitizer.

## Not included (next steps)

- Segment merging: deleted documents stay in old segments until a merge, so document frequencies count them (Lucene behaves the same way).
- Phrase and positional queries (postings store frequencies, not positions).
- WAND or block-max pruning for faster top-k on long OR queries.
- A real Kafka client in place of the file log: the consumer logic maps one-to-one onto a consumer group's commit.

## License

MIT
