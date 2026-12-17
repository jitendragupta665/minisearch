// Variable-byte (VByte) compression for sorted posting lists.
//
// Doc IDs in a posting list are sorted, so we store the gaps between
// consecutive IDs ("d-gaps"). Small gaps need few bytes: each byte holds
// 7 bits of the number and the high bit marks "more bytes follow".
//   gap 5      -> 1 byte
//   gap 300    -> 2 bytes
//   gap 70000  -> 3 bytes
#pragma once

#include <cstdint>
#include <stdexcept>
#include <vector>

namespace minisearch {

inline void vbyte_put(std::vector<uint8_t>& out, uint32_t v) {
    while (v >= 0x80) {
        out.push_back(static_cast<uint8_t>(v | 0x80));
        v >>= 7;
    }
    out.push_back(static_cast<uint8_t>(v));
}

inline uint32_t vbyte_get(const std::vector<uint8_t>& in, size_t& pos) {
    uint32_t v = 0;
    int shift = 0;
    while (true) {
        if (pos >= in.size()) throw std::runtime_error("vbyte: truncated input");
        uint8_t b = in[pos++];
        v |= static_cast<uint32_t>(b & 0x7F) << shift;
        if (!(b & 0x80)) return v;
        shift += 7;
        if (shift > 28) throw std::runtime_error("vbyte: value too long");
    }
}

// One compressed posting list: (doc id, term frequency) pairs, doc ids
// strictly increasing.
class PostingList {
public:
    void append(uint32_t doc, uint32_t tf) {
        if (count_ && doc <= last_) throw std::logic_error("postings must be increasing");
        vbyte_put(bytes_, count_ ? doc - last_ : doc);
        vbyte_put(bytes_, tf);
        last_ = doc;
        ++count_;
    }
    size_t size() const { return count_; }
    size_t byte_size() const { return bytes_.size(); }

    struct Entry { uint32_t doc; uint32_t tf; };

    std::vector<Entry> decode() const {
        std::vector<Entry> out;
        out.reserve(count_);
        size_t pos = 0;
        uint32_t doc = 0;
        for (size_t i = 0; i < count_; ++i) {
            uint32_t gap = vbyte_get(bytes_, pos);
            doc = i ? doc + gap : gap;
            out.push_back({doc, vbyte_get(bytes_, pos)});
        }
        return out;
    }

private:
    std::vector<uint8_t> bytes_;
    uint32_t last_ = 0;
    size_t count_ = 0;
};

}  // namespace minisearch
