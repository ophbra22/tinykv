#pragma once
#include "store.hpp"
#include <cstddef>
#include <string_view>
#include <vector>

namespace tinykv {
// Largest request array accepted. Supported commands need at most three
// arguments; longer arrays are still parsed so the server can answer them
// with an arity error instead of dropping the connection.
inline constexpr std::size_t max_args = 64;
// Largest request frame in bytes: three maximum-size arguments plus headers.
inline constexpr std::size_t max_frame = 3 * max_argument + 1024;
enum class State { incomplete, invalid, complete };
struct Request {
    State state = State::incomplete;
    std::size_t consumed = 0;
    std::vector<std::string_view> args;
};
// Parses one RESP2 array of bulk strings from the front of `bytes`.
// The returned views point into `bytes`.
Request parse(std::string_view bytes);
}
