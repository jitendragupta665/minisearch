#include "minisearch/segment.hpp"

#include <algorithm>
#include <cctype>
#include <map>

namespace minisearch {

std::vector<std::string> tokenize(const std::string& text) {
    std::vector<std::string> out;
    std::string cur;
    for (unsigned char c : text) {
        if (std::isalnum(c)) {
            cur.push_back(static_cast<char>(std::tolower(c)));
        } else if (!cur.empty()) {
            out.push_back(std::move(cur));
            cur.clear();
        }
    }
    if (!cur.empty()) out.push_back(std::move(cur));
    return out;
}

Segment::Segment(const std::vector<DocInput>& docs) {
    // term -> list of (local doc, tf); built in doc order so lists are sorted.
    std::map<std::string, std::vector<std::pair<uint32_t, uint32_t>>> tmp;
    for (const auto& d : docs) {
        uint32_t local = static_cast<uint32_t>(ext_ids_.size());
        ext_ids_.push_back(d.id);
        auto toks = tokenize(d.text);
        doc_lens_.push_back(static_cast<uint32_t>(toks.size()));
        total_len_ += toks.size();
        std::unordered_map<std::string, uint32_t> tf;
        for (auto& t : toks) ++tf[t];
        for (auto& [term, n] : tf) tmp[term].push_back({local, n});
    }
    for (auto& [term, list] : tmp) {
        std::sort(list.begin(), list.end());
        PostingList pl;
        for (auto& [doc, n] : list) pl.append(doc, n);
        index_.emplace(term, std::move(pl));
    }
}

size_t Segment::posting_bytes() const {
    size_t n = 0;
    for (auto& [_, pl] : index_) n += pl.byte_size();
    return n;
}

}  // namespace minisearch
