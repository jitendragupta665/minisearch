#include "minisearch/index.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <future>
#include <queue>
#include <unordered_map>

namespace minisearch {

namespace {

constexpr double kK1 = 1.2;
constexpr double kB = 0.75;

struct GlobalStats {
    double n = 0;        // live documents
    double avgdl = 0;    // average document length
    std::vector<double> idf;  // per query term
};

// Galloping (exponential) search: first index >= target in v[lo..].
// For a short list intersected with a long one this costs O(log gap)
// per probe instead of walking the long list element by element.
size_t gallop(const std::vector<PostingList::Entry>& v, size_t lo, uint32_t target) {
    size_t step = 1, hi = lo;
    while (hi < v.size() && v[hi].doc < target) {
        lo = hi + 1;
        hi += step;
        step <<= 1;
    }
    hi = std::min(hi, v.size());
    auto it = std::lower_bound(v.begin() + static_cast<long>(lo), v.begin() + static_cast<long>(hi), target,
                               [](const PostingList::Entry& e, uint32_t t) { return e.doc < t; });
    return static_cast<size_t>(it - v.begin());
}

// Min-heap on score (ties: larger id is worse) so the worst hit is on top
// and can be evicted in O(log k) when a better one arrives.
struct WorseOnTop {
    bool operator()(const Hit& a, const Hit& b) const {
        return a.score > b.score || (a.score == b.score && a.id < b.id);
    }
};
using TopK = std::priority_queue<Hit, std::vector<Hit>, WorseOnTop>;

TopK make_topk() { return TopK(); }

void offer(TopK& heap, size_t k, Hit h) {
    if (heap.size() < k) {
        heap.push(h);
    } else if (h.score > heap.top().score ||
               (h.score == heap.top().score && h.id < heap.top().id)) {
        heap.pop();
        heap.push(h);
    }
}

double bm25(double idf, uint32_t tf, uint32_t dl, double avgdl) {
    double norm = kK1 * (1 - kB + kB * (avgdl > 0 ? dl / avgdl : 1.0));
    return idf * (tf * (kK1 + 1)) / (tf + norm);
}

std::vector<Hit> search_snapshot(const Snapshot& snap, const std::vector<std::string>& terms,
                                 const GlobalStats& gs, size_t k, Mode mode, uint64_t* scored) {
    TopK heap = make_topk();
    for (const auto& view : snap.segments) {
        const Segment& seg = *view.seg;
        const auto& deleted = *view.deleted;
        std::vector<std::vector<PostingList::Entry>> lists(terms.size());
        bool any_missing = false;
        for (size_t i = 0; i < terms.size(); ++i) {
            if (const PostingList* pl = seg.postings(terms[i])) lists[i] = pl->decode();
            else any_missing = true;
        }

        if (mode == Mode::And) {
            if (any_missing) continue;
            // Drive the intersection from the shortest list.
            std::vector<size_t> order(terms.size());
            for (size_t i = 0; i < order.size(); ++i) order[i] = i;
            std::sort(order.begin(), order.end(),
                      [&](size_t a, size_t b) { return lists[a].size() < lists[b].size(); });
            std::vector<size_t> pos(terms.size(), 0);
            std::vector<uint32_t> tf(terms.size());
            for (const auto& e : lists[order[0]]) {
                bool all = true;
                tf[order[0]] = e.tf;
                for (size_t j = 1; j < order.size() && all; ++j) {
                    size_t t = order[j];
                    pos[t] = gallop(lists[t], pos[t], e.doc);
                    if (pos[t] >= lists[t].size() || lists[t][pos[t]].doc != e.doc) all = false;
                    else tf[t] = lists[t][pos[t]].tf;
                }
                if (!all || deleted[e.doc]) continue;
                // Sum in query-term order, not intersection order: floating
                // point addition is not associative, and the intersection
                // order depends on list lengths, which differ between shard
                // layouts. A fixed order gives bit-identical scores whatever
                // the number of shards or segments.
                double score = 0;
                for (size_t t = 0; t < terms.size(); ++t)
                    score += bm25(gs.idf[t], tf[t], seg.doc_len(e.doc), gs.avgdl);
                ++*scored;
                offer(heap, k, {seg.ext_id(e.doc), score});
            }
        } else {
            std::unordered_map<uint32_t, double> acc;
            for (size_t t = 0; t < terms.size(); ++t)
                for (const auto& e : lists[t])
                    if (!deleted[e.doc])
                        acc[e.doc] += bm25(gs.idf[t], e.tf, seg.doc_len(e.doc), gs.avgdl);
            for (auto& [doc, score] : acc) {
                ++*scored;
                offer(heap, k, {seg.ext_id(doc), score});
            }
        }
    }
    std::vector<Hit> out;
    while (!heap.empty()) { out.push_back(heap.top()); heap.pop(); }
    std::reverse(out.begin(), out.end());
    return out;
}

}  // namespace

Index::Index(size_t num_shards) {
    if (num_shards == 0) num_shards = 1;
    for (size_t i = 0; i < num_shards; ++i) shards_.push_back(std::make_unique<Shard>());
}

Shard& Index::shard_for(uint64_t id) const {
    // splitmix64 finaliser: spreads sequential ids evenly across shards.
    uint64_t x = id + 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    x ^= x >> 31;
    return *shards_[x % shards_.size()];
}

void Index::upsert(const DocInput& doc) { shard_for(doc.id).upsert(doc); }
bool Index::remove(uint64_t id) { return shard_for(id).remove(id); }
void Index::refresh() { for (auto& s : shards_) s->refresh(); }

uint64_t Index::live_docs() const {
    uint64_t n = 0;
    for (auto& s : shards_) n += s->snapshot()->live_docs;
    return n;
}

size_t Index::posting_bytes() const {
    size_t n = 0;
    for (auto& s : shards_)
        for (auto& v : s->snapshot()->segments) n += v.seg->posting_bytes();
    return n;
}

std::vector<Hit> Index::search(const std::string& query, size_t k, Mode mode,
                               SearchStats* stats) const {
    std::vector<std::string> terms = tokenize(query);
    std::sort(terms.begin(), terms.end());
    terms.erase(std::unique(terms.begin(), terms.end()), terms.end());
    if (terms.empty() || k == 0) return {};

    // Phase 1: one consistent snapshot per shard, and global statistics.
    // Document frequency counts postings including not-yet-purged deleted
    // documents, as Lucene does; it only shifts idf slightly.
    std::vector<std::shared_ptr<const Snapshot>> snaps;
    GlobalStats gs;
    std::vector<double> df(terms.size(), 0);
    double total_len = 0;
    for (auto& s : shards_) {
        snaps.push_back(s->snapshot());
        gs.n += static_cast<double>(snaps.back()->live_docs);
        total_len += static_cast<double>(snaps.back()->live_len);
        for (auto& v : snaps.back()->segments)
            for (size_t i = 0; i < terms.size(); ++i)
                if (auto* pl = v.seg->postings(terms[i])) df[i] += static_cast<double>(pl->size());
    }
    if (gs.n == 0) return {};
    gs.avgdl = total_len / gs.n;
    for (double d : df) gs.idf.push_back(std::log(1.0 + (gs.n - d + 0.5) / (d + 0.5)));

    // Phase 2: score every shard in parallel with the same statistics.
    std::vector<std::future<std::vector<Hit>>> futs;
    std::vector<uint64_t> scored(snaps.size(), 0);
    for (size_t i = 0; i < snaps.size(); ++i)
        futs.push_back(std::async(std::launch::async, search_snapshot, std::cref(*snaps[i]),
                                  std::cref(terms), std::cref(gs), k, mode, &scored[i]));

    TopK heap = make_topk();
    for (auto& f : futs)
        for (const Hit& h : f.get()) offer(heap, k, h);
    if (stats) for (auto n : scored) stats->candidates += n;

    std::vector<Hit> out;
    while (!heap.empty()) { out.push_back(heap.top()); heap.pop(); }
    std::reverse(out.begin(), out.end());
    return out;
}

}  // namespace minisearch
