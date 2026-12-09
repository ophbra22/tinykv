// libFuzzer target for the RESP parser.
//
// Build and run with `make fuzz` (needs clang). The parser takes untrusted
// network input, so besides memory safety (checked by ASan/UBSan) this target
// checks the properties the server loop relies on.
#include "../src/resp.hpp"
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const std::string_view bytes(reinterpret_cast<const char*>(data), size);
    const auto r = tinykv::parse(bytes);
    if (r.state != tinykv::State::complete) {
        // Only complete requests carry arguments or consume input.
        if (r.consumed != 0 || !r.args.empty()) std::abort();
        return 0;
    }
    // A complete request consumes a bounded, non-empty prefix of the input.
    if (r.consumed == 0 || r.consumed > size || r.consumed > tinykv::max_frame) std::abort();
    if (r.args.empty() || r.args.size() > tinykv::max_args) std::abort();
    for (const auto arg : r.args) {
        if (arg.size() > tinykv::max_argument) std::abort();
        // Every argument must point inside the consumed prefix.
        if (arg.data() < bytes.data() || arg.data() + arg.size() > bytes.data() + r.consumed)
            std::abort();
    }
    // Parsing depends only on the frame itself, not on bytes after it.
    const auto again = tinykv::parse(bytes.substr(0, r.consumed));
    if (again.state != tinykv::State::complete || again.consumed != r.consumed ||
        again.args != r.args)
        std::abort();
    // Any strict prefix of a complete frame is incomplete, never invalid.
    // (This is what lets the server wait for more bytes from TCP.)
    const auto prefix = tinykv::parse(bytes.substr(0, r.consumed - 1));
    if (prefix.state != tinykv::State::incomplete) std::abort();
    return 0;
}
