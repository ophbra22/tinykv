#include "resp.hpp"
#include <charconv>

namespace tinykv {
namespace {
Request status(State state) {
    Request r;
    r.state = state;
    return r;
}
}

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
    std::size_t count = 0;
    if ((r.state = number('*', count)) != State::complete) return r;
    if (count == 0 || count > max_args) return status(State::invalid);
    r.args.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        std::size_t len = 0;
        if ((r.state = number('$', len)) != State::complete) return status(r.state);
        // Reject a frame as soon as its declared size is too large, so the
        // server never buffers more than max_frame bytes for one request.
        if (len > max_argument || pos + len + 2 > max_frame) return status(State::invalid);
        if (bytes.size() - pos < len + 2) return status(State::incomplete);
        if (bytes.substr(pos + len, 2) != "\r\n") return status(State::invalid);
        r.args.push_back(bytes.substr(pos, len));
        pos += len + 2;
    }
    r.consumed = pos;
    return r;
}
}
