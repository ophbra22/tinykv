#pragma once
#include <array>
#include <cstddef>
#include <string_view>

namespace tinykv {
enum class State { incomplete, invalid, complete };
struct Request {
    State state = State::incomplete;
    std::size_t consumed = 0, count = 0;
    std::array<std::string_view, 3> args{};
};
Request parse(std::string_view bytes);
}
