#include "minisearch/update_log.hpp"

#include <cstdio>
#include <fstream>
#include <stdexcept>

namespace minisearch {

namespace {
std::string one_line(const std::string& s) {
    std::string out = s;
    for (char& c : out)
        if (c == '\n' || c == '\r') c = ' ';
    return out;
}
}  // namespace

void UpdateLog::append_upsert(uint64_t id, const std::string& text) {
    std::ofstream f(path_, std::ios::app | std::ios::binary);
    f << "U " << id << ' ' << one_line(text) << '\n';
    if (!f) throw std::runtime_error("update log: append failed");
}

void UpdateLog::append_delete(uint64_t id) {
    std::ofstream f(path_, std::ios::app | std::ios::binary);
    f << "D " << id << '\n';
    if (!f) throw std::runtime_error("update log: append failed");
}

Consumer::Consumer(std::string log_path, std::string offset_path)
    : log_path_(std::move(log_path)), offset_path_(std::move(offset_path)) {
    std::ifstream f(offset_path_);
    if (f) f >> offset_;
}

size_t Consumer::apply(Index& index, size_t max_records, uint64_t& new_offset) {
    std::ifstream f(log_path_, std::ios::binary);
    new_offset = offset_;
    if (!f) return 0;
    f.seekg(static_cast<std::streamoff>(offset_));
    size_t n = 0;
    std::string line;
    while (n < max_records) {
        std::streampos start = f.tellg();
        if (!std::getline(f, line)) break;
        if (f.eof()) {
            // A record without its trailing newline is still being written
            // by the producer: leave it for the next poll.
            f.clear();
            f.seekg(start);
            break;
        }
        new_offset = static_cast<uint64_t>(f.tellg());
        if (line.size() < 3) continue;
        size_t sp = line.find(' ', 2);
        uint64_t id = std::stoull(line.substr(2, sp == std::string::npos ? std::string::npos : sp - 2));
        if (line[0] == 'U') index.upsert({id, sp == std::string::npos ? "" : line.substr(sp + 1)});
        else if (line[0] == 'D') index.remove(id);
        ++n;
    }
    index.refresh();
    return n;
}

void Consumer::commit(uint64_t offset) {
    // Write-then-rename so a crash never leaves a half-written offset file.
    std::string tmp = offset_path_ + ".tmp";
    {
        std::ofstream f(tmp, std::ios::trunc);
        f << offset;
        if (!f) throw std::runtime_error("consumer: cannot write offset");
    }
    if (std::rename(tmp.c_str(), offset_path_.c_str()) != 0)
        throw std::runtime_error("consumer: cannot commit offset");
    offset_ = offset;
}

size_t Consumer::poll(Index& index, size_t max_records) {
    uint64_t next;
    size_t n = apply(index, max_records, next);
    if (next != offset_) commit(next);
    return n;
}

size_t Consumer::poll_without_commit(Index& index, size_t max_records) {
    uint64_t next;
    return apply(index, max_records, next);
}

}  // namespace minisearch
