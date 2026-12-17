// Indexing throughput, compression and query latency on a synthetic corpus.
// Usage: bench_minisearch [num_docs]
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "minisearch/index.hpp"

using namespace minisearch;
using Clock = std::chrono::steady_clock;

static std::string make_doc(std::mt19937& rng, std::uniform_real_distribution<double>& u) {
    // ~50 words, Zipf-ish over a 50,000-word vocabulary.
    std::string s;
    for (int i = 0; i < 50; ++i) {
        int w = static_cast<int>(std::pow(50000.0, u(rng) * u(rng)));
        s += "t" + std::to_string(w) + ' ';
    }
    return s;
}

static double pct(std::vector<double> v, double p) {
    std::sort(v.begin(), v.end());
    return v[static_cast<size_t>(p * static_cast<double>(v.size() - 1))];
}

int main(int argc, char** argv) {
    size_t n = argc > 1 ? std::strtoul(argv[1], nullptr, 10) : 200000;
    std::mt19937 rng(1);
    std::uniform_real_distribution<double> u(0, 1);
    std::vector<std::string> docs;
    docs.reserve(n);
    size_t raw_bytes = 0;
    for (size_t i = 0; i < n; ++i) { docs.push_back(make_doc(rng, u)); raw_bytes += docs.back().size(); }

    std::vector<std::string> queries;
    for (int i = 0; i < 300; ++i) {
        int a = static_cast<int>(std::pow(50000.0, u(rng) * u(rng)));
        int b = static_cast<int>(std::pow(50000.0, u(rng) * u(rng)));
        queries.push_back("t" + std::to_string(a) + " t" + std::to_string(b));
    }

    std::printf("%zu documents, %.1f MB of text, %u hardware threads\n", n, static_cast<double>(raw_bytes) / 1e6,
                std::thread::hardware_concurrency());
    std::printf("%-7s %14s %12s %10s %10s %10s\n", "shards", "index docs/s", "postings MB",
                "AND p50", "AND p99", "OR p99");
    for (size_t shards : {1, 2, 4, 8}) {
        Index ix(shards);
        auto t0 = Clock::now();
        for (size_t i = 0; i < n; ++i) {
            ix.upsert({i + 1, docs[i]});
            if ((i + 1) % 20000 == 0) ix.refresh();  // a new segment every 20k docs
        }
        ix.refresh();
        double secs = std::chrono::duration<double>(Clock::now() - t0).count();

        std::vector<double> and_ms, or_ms;
        for (auto& q : queries) {
            auto a = Clock::now();
            ix.search(q, 10, Mode::And);
            auto b = Clock::now();
            ix.search(q, 10, Mode::Or);
            auto c = Clock::now();
            and_ms.push_back(std::chrono::duration<double, std::milli>(b - a).count());
            or_ms.push_back(std::chrono::duration<double, std::milli>(c - b).count());
        }
        std::printf("%-7zu %14.0f %12.1f %8.2fms %8.2fms %8.2fms\n", shards, static_cast<double>(n) / secs,
                    static_cast<double>(ix.posting_bytes()) / 1e6, pct(and_ms, 0.5), pct(and_ms, 0.99), pct(or_ms, 0.99));
    }
    return 0;
}
