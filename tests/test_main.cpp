// Self-contained tests (no framework): every check prints on failure and the
// process exits non-zero if any failed.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <map>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

#include "minisearch/index.hpp"
#include "minisearch/update_log.hpp"
#include "minisearch/varbyte.hpp"

using namespace minisearch;

static int failures = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                          \
        }                                                                        \
    } while (0)

static std::vector<uint64_t> ids(const std::vector<Hit>& hits) {
    std::vector<uint64_t> v;
    for (auto& h : hits) v.push_back(h.id);
    return v;
}

// ---------------------------------------------------------------------------
static void test_varbyte_roundtrip() {
    std::vector<uint8_t> buf;
    std::vector<uint32_t> vals = {0, 1, 127, 128, 300, 16383, 16384, 70000, 0xFFFFFFFFu};
    for (auto v : vals) vbyte_put(buf, v);
    size_t pos = 0;
    for (auto v : vals) CHECK(vbyte_get(buf, pos) == v);
    CHECK(pos == buf.size());

    PostingList pl;
    pl.append(3, 1); pl.append(5, 2); pl.append(100000, 7);
    auto d = pl.decode();
    CHECK(d.size() == 3 && d[0].doc == 3 && d[1].doc == 5 && d[2].doc == 100000 && d[2].tf == 7);
    bool threw = false;
    try { pl.append(5, 1); } catch (const std::logic_error&) { threw = true; }
    CHECK(threw);
}

static void test_basic_and_or() {
    Index ix(3);
    ix.upsert({1, "the quick brown fox"});
    ix.upsert({2, "the lazy brown dog"});
    ix.upsert({3, "quick quick quick"});
    // Not visible before refresh: near-real-time, not real-time.
    CHECK(ix.search("brown", 10).empty());
    ix.refresh();
    auto a = ids(ix.search("brown", 10));
    std::sort(a.begin(), a.end());
    CHECK((a == std::vector<uint64_t>{1, 2}));
    CHECK((ids(ix.search("quick brown", 10, Mode::And)) == std::vector<uint64_t>{1}));
    // BM25 by hand (N=3, avgdl=11/3): "dog" is in 1 doc, idf=ln(1+2.5/1.5)=0.98;
    // "quick" is in 2 docs, idf=ln(1+1.5/2.5)=0.47. Doc 2 scores 0.95 from the
    // rare "dog"; doc 3 scores 0.77 from three "quick"s; doc 1 scores 0.37.
    auto o = ids(ix.search("quick dog", 10, Mode::Or));
    CHECK((o == std::vector<uint64_t>{2, 3, 1}));
    auto oh = ix.search("quick dog", 10, Mode::Or);
    CHECK(std::fabs(oh[0].score - 0.9459) < 0.001);
    CHECK(ix.search("nothing", 10).empty());
    CHECK(ix.search("", 10).empty());
    CHECK(ix.search("QUICK!!", 10).size() == 2);  // case and punctuation folded
}

static void test_update_and_delete() {
    Index ix(2);
    ix.upsert({7, "alpha beta"});
    ix.refresh();
    ix.upsert({7, "gamma delta"});  // update a flushed doc
    CHECK(ix.search("alpha", 5).size() == 1);  // old version until refresh
    ix.refresh();
    CHECK(ix.search("alpha", 5).empty());
    CHECK(ix.search("gamma", 5).size() == 1);
    CHECK(ix.live_docs() == 1);

    ix.upsert({8, "gamma"});
    ix.upsert({8, "epsilon"});      // update while still buffered
    ix.refresh();
    CHECK((ids(ix.search("gamma", 5)) == std::vector<uint64_t>{7}));

    CHECK(ix.remove(7));
    CHECK(!ix.remove(999));
    ix.refresh();
    CHECK(ix.search("gamma", 5).empty());
    CHECK(ix.live_docs() == 1);

    ix.upsert({9, "zeta"});
    CHECK(ix.remove(9));            // delete while still buffered
    ix.refresh();
    CHECK(ix.search("zeta", 5).empty());
}

// Reference implementation: brute force over a map of live documents.
struct Oracle {
    std::map<uint64_t, std::string> docs;
    std::set<uint64_t> match(const std::string& q, Mode mode) const {
        auto qt = tokenize(q);
        std::set<uint64_t> out;
        for (auto& [id, text] : docs) {
            auto t = tokenize(text);
            std::set<std::string> ts(t.begin(), t.end());
            bool all = true, any = false;
            for (auto& w : qt) {
                if (ts.count(w)) any = true;
                else all = false;
            }
            if (mode == Mode::And ? all : any) out.insert(id);
        }
        return out;
    }
};

static std::string random_text(std::mt19937& rng) {
    // Zipf-like vocabulary: low-numbered words are much more common.
    std::uniform_real_distribution<double> u(0, 1);
    std::uniform_int_distribution<int> len(3, 12);
    std::string s;
    int n = len(rng);
    for (int i = 0; i < n; ++i) {
        int w = static_cast<int>(std::pow(40.0, u(rng)));
        s += "w" + std::to_string(w) + " ";
    }
    return s;
}

// Random upserts, deletes and refreshes; after every refresh the matching
// set must equal the brute-force oracle, and a 1-shard and a 4-shard index
// fed the same operations must return identical ranked results, because
// both score with the same global statistics.
static void test_randomised_against_oracle() {
    std::mt19937 rng(42);
    Index one(1), four(4);
    Oracle oracle;
    std::uniform_int_distribution<int> op(0, 9), idd(1, 300);
    std::vector<std::string> queries = {"w1", "w2 w3", "w1 w5 w7", "w10", "w30 w1", "w0 w2"};
    int checks = 0;
    for (int step = 0; step < 4000; ++step) {
        int o = op(rng);
        uint64_t id = static_cast<uint64_t>(idd(rng));
        if (o < 6) {
            std::string t = random_text(rng);
            one.upsert({id, t}); four.upsert({id, t}); oracle.docs[id] = t;
        } else if (o < 8) {
            bool a = one.remove(id), b = four.remove(id);
            CHECK(a == b);
            oracle.docs.erase(id);
        } else {
            one.refresh(); four.refresh();
            CHECK(one.live_docs() == oracle.docs.size());
            CHECK(four.live_docs() == oracle.docs.size());
            for (auto& q : queries)
                for (Mode m : {Mode::And, Mode::Or}) {
                    auto r1 = one.search(q, 1000, m);
                    auto r4 = four.search(q, 1000, m);
                    std::set<uint64_t> got;
                    for (auto& h : r4) got.insert(h.id);
                    CHECK(got == oracle.match(q, m));
                    CHECK(r1.size() == r4.size());
                    for (size_t i = 0; i < std::min(r1.size(), r4.size()); ++i) {
                        CHECK(r1[i].id == r4[i].id);
                        CHECK(std::fabs(r1[i].score - r4[i].score) < 1e-9);
                    }
                    ++checks;
                }
        }
    }
    CHECK(checks > 100);
}

static void test_topk_is_prefix_of_full_ranking() {
    Index ix(4);
    std::mt19937 rng(7);
    for (uint64_t id = 1; id <= 2000; ++id) ix.upsert({id, random_text(rng)});
    ix.refresh();
    auto full = ix.search("w1 w2", 100000, Mode::Or);
    auto top = ix.search("w1 w2", 10, Mode::Or);
    CHECK(top.size() == 10);
    for (size_t i = 0; i < top.size(); ++i) CHECK(top[i].id == full[i].id);
    for (size_t i = 1; i < full.size(); ++i) CHECK(full[i - 1].score >= full[i].score);
}

// Readers search continuously while a writer upserts and refreshes. Every
// snapshot is consistent: doc N is only ever indexed together with its
// "batch" marker, so a reader must never see a partial batch.
static void test_concurrent_readers() {
    Index ix(4);
    std::atomic<bool> stop{false};
    std::atomic<int> bad{0}, searches{0};
    std::vector<std::thread> readers;
    for (int r = 0; r < 4; ++r)
        readers.emplace_back([&] {
            while (!stop) {
                size_t marker = ix.search("marker", 100000).size();
                size_t body = ix.search("body", 100000).size();
                // Writer adds both words to the same docs in one refresh;
                // between our two queries a refresh may add more, never fewer.
                if (body < marker) ++bad;
                ++searches;
            }
        });
    for (uint64_t id = 1; id <= 3000; ++id) {
        ix.upsert({id, "marker body text"});
        if (id % 50 == 0) ix.refresh();
    }
    ix.refresh();
    stop = true;
    for (auto& t : readers) t.join();
    CHECK(bad == 0);
    CHECK(searches > 0);
    CHECK(ix.search("marker", 100000).size() == 3000);
}

static void test_update_log_at_least_once() {
    char dir[] = "/tmp/minisearch-test-XXXXXX";
    CHECK(mkdtemp(dir) != nullptr);
    std::string log = std::string(dir) + "/log", off = std::string(dir) + "/offset";
    UpdateLog L(log);
    L.append_upsert(1, "red apple");
    L.append_upsert(2, "green apple\nwith newline");
    L.append_delete(1);

    {
        Index ix(2);
        Consumer c(log, off);
        CHECK(c.poll(ix, 100) == 3);
        CHECK((ids(ix.search("apple", 10)) == std::vector<uint64_t>{2}));
        CHECK(ix.search("newline", 10).size() == 1);  // newline folded, record intact
    }

    // New records; a consumer applies them but "crashes" before committing.
    L.append_upsert(3, "blue apple");
    Index fresh(2);
    {
        Consumer c(log, off);
        CHECK(c.poll_without_commit(fresh, 100) == 1);
    }
    // Restart: the same record is delivered again; applying it twice is harmless.
    Consumer c2(log, off);
    CHECK(c2.poll(fresh, 100) == 1);
    CHECK(fresh.search("blue", 10).size() == 1);
    CHECK(fresh.live_docs() == 1);
    CHECK(c2.poll(fresh, 100) == 0);  // nothing new

    // A half-written record (no newline yet) is not consumed.
    { FILE* f = std::fopen(log.c_str(), "a"); std::fputs("U 4 purple", f); std::fclose(f); }
    CHECK(c2.poll(fresh, 100) == 0);
    { FILE* f = std::fopen(log.c_str(), "a"); std::fputs(" grape\n", f); std::fclose(f); }
    CHECK(c2.poll(fresh, 100) == 1);
    CHECK(fresh.search("purple grape", 10).size() == 1);
}

int main() {
    test_varbyte_roundtrip();
    test_basic_and_or();
    test_update_and_delete();
    test_randomised_against_oracle();
    test_topk_is_prefix_of_full_ranking();
    test_concurrent_readers();
    test_update_log_at_least_once();
    if (failures) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("all tests passed\n");
    return 0;
}
