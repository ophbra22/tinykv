#include "resp.hpp"
#include "store.hpp"
#include <charconv>

namespace tinykv {
Request parse(std::string_view bytes) {
    Request r;
    std::size_t pos = 0;
    auto number = [&](char prefix, std::size_t& n) {
        if (pos == bytes.size()) return State::incomplete;
        if (bytes[pos++] != prefix) return State::invalid;
        const auto line = bytes.substr(pos, 12);
        const auto end = line.find("\r\n");
        if (end == line.npos)
            return line.size() == 12 ? State::invalid : State::incomplete;
        const auto [ptr, ec] = std::from_chars(line.data(), line.data() + end, n);
        if (ec != std::errc{} || ptr != line.data() + end) return State::invalid;
        pos += end + 2;
        return State::complete;
    };
    if ((r.state = number('*', r.count)) != State::complete) return r;
    if (r.count == 0 || r.count > r.args.size())
        return {State::invalid};
    for (std::size_t i = 0; i < r.count; ++i) {
        std::size_t len = 0;
        if ((r.state = number('$', len)) != State::complete) return r;
        if (len > max_argument) return {State::invalid};
        if (bytes.size() - pos < len + 2) return {State::incomplete};
        if (bytes.substr(pos + len, 2) != "\r\n") return {State::invalid};
        r.args[i] = bytes.substr(pos, len);
        pos += len + 2;
    }
    r.consumed = pos;
    return r;
}
}
