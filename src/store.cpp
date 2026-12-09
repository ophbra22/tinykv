#include "store.hpp"
#include <cerrno>
#include <cstdint>
#include <fcntl.h>
#include <stdexcept>
#include <string_view>
#include <sys/file.h>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>

namespace tinykv {
namespace {
constexpr std::string_view magic = "TKV1";
constexpr std::size_t header_size = 12, min_payload = 5;
constexpr std::size_t max_payload = min_payload + 2 * max_argument;
[[noreturn]] void sys_error(const char* action) {
    throw std::system_error(errno, std::generic_category(), action);
}
void sync_file(int fd) {
    while (::fsync(fd) < 0) if (errno != EINTR) sys_error("fsync");
}
void put32(std::string& out, std::uint32_t n) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<char>((n >> (8 * i)) & 255U));
}
std::uint32_t get32(std::string_view bytes) {
    std::uint32_t n = 0;
    for (int i = 0; i < 4; ++i)
        n |= static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[i])) << (8 * i);
    return n;
}
std::uint32_t crc(std::string_view bytes) {
    std::uint32_t n = 0xffffffffU;
    for (unsigned char b : bytes) {
        n ^= b;
        for (int i = 0; i < 8; ++i) n = (n >> 1) ^ ((n & 1U) ? 0xedb88320U : 0U);
    }
    return ~n;
}
std::size_t read_up_to(int fd, char* dest, std::size_t len) {
    std::size_t done = 0;
    while (done < len) {
        auto n = ::read(fd, dest + done, len - done);
        if (n == 0) break;
        if (n < 0) { if (errno == EINTR) continue; sys_error("read WAL"); }
        done += static_cast<std::size_t>(n);
    }
    return done;
}
void write_all(int fd, std::string_view bytes) {
    while (!bytes.empty()) {
        auto n = ::write(fd, bytes.data(), bytes.size());
        if (n < 0) { if (errno == EINTR) continue; sys_error("write WAL"); }
        if (!n) throw std::runtime_error("zero-length WAL write");
        bytes.remove_prefix(static_cast<std::size_t>(n));
    }
}
}

Store::Store(const std::filesystem::path& log) {
    // O_APPEND sends every record to the end of the log. O_NOFOLLOW and the
    // S_ISREG check refuse symlinks and special files; O_NONBLOCK only keeps
    // open() from hanging if the path is a FIFO.
    fd_ = ::open(log.c_str(), O_RDWR | O_CREAT | O_APPEND | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600);
    if (fd_ < 0) sys_error("open WAL");
    try {
        struct stat info{};
        if (::fstat(fd_, &info) < 0) sys_error("stat WAL");
        if (!S_ISREG(info.st_mode)) throw std::runtime_error("WAL must be a regular file");
        // One writer per log: a second server on the same file would
        // interleave records.
        if (::flock(fd_, LOCK_EX | LOCK_NB) < 0) sys_error("lock WAL");
        recover();
        // Sync the directory too, so a newly created log file itself
        // survives a crash, not only the data written to it.
        auto parent = log.parent_path();
        if (parent.empty()) parent = ".";
        int dir = ::open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (dir < 0) sys_error("open WAL directory");
        try { sync_file(dir); } catch (...) { ::close(dir); throw; }
        ::close(dir);
    } catch (...) { ::close(fd_); throw; }
}
Store::~Store() { ::close(fd_); }

// Replays the log into memory. A short final header or payload is what a
// crash in the middle of append() leaves behind, so it is truncated. A
// complete record that fails its checksum or structure checks is not a crash
// artifact, so startup stops instead of silently dropping data.
void Store::recover() {
    off_t complete = 0;
    auto trim = [&] {
        if (::ftruncate(fd_, complete) < 0) sys_error("truncate partial WAL tail");
        sync_file(fd_);
    };
    for (;;) {
        std::string header(header_size, '\0');
        auto got = read_up_to(fd_, header.data(), header.size());
        if (got == 0) return;
        if (got != header.size()) { trim(); return; }
        if (!header.starts_with(magic)) throw std::runtime_error("bad WAL magic");
        auto len = get32(std::string_view(header).substr(4, 4));
        if (len < min_payload || len > max_payload) throw std::runtime_error("bad WAL length");
        std::string payload(len, '\0');
        if (read_up_to(fd_, payload.data(), len) != len) { trim(); return; }
        if (crc(payload) != get32(std::string_view(header).substr(8, 4)))
            throw std::runtime_error("WAL checksum mismatch");
        auto key_len = get32(std::string_view(payload).substr(1, 4));
        if (key_len > max_argument || key_len > len - min_payload ||
            len - min_payload - key_len > max_argument)
            throw std::runtime_error("bad WAL key/value length");
        auto key = payload.substr(min_payload, key_len);
        if (payload[0] == 'S') entries_.insert_or_assign(std::move(key), payload.substr(min_payload + key_len));
        else if (payload[0] == 'D' && len == min_payload + key_len) entries_.erase(key);
        else throw std::runtime_error("bad WAL operation");
        complete += static_cast<off_t>(header.size() + payload.size());
    }
}

std::optional<std::string> Store::get(const std::string& key) const {
    auto it = entries_.find(key);
    if (it == entries_.end()) return {};
    return it->second;
}
void Store::append(char op, const std::string& key, const std::string& value) {
    if (key.size() > max_argument || value.size() > max_argument)
        throw std::length_error("key or value exceeds limit");
    std::string payload(1, op);
    put32(payload, static_cast<std::uint32_t>(key.size()));
    payload += key;
    payload += value;
    std::string record(magic);
    put32(record, static_cast<std::uint32_t>(payload.size()));
    put32(record, crc(payload));
    record += payload;
    write_all(fd_, record);
    // Durability point: the record is on disk before the in-memory map
    // changes and before the client is told the write succeeded.
    sync_file(fd_);
}
void Store::set(const std::string& key, const std::string& value) {
    append('S', key, value);
    entries_.insert_or_assign(key, value);
}
bool Store::erase(const std::string& key) {
    if (!entries_.contains(key)) return false;
    append('D', key, {});
    entries_.erase(key);
    return true;
}
}
