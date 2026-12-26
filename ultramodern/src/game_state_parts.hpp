#ifndef __ULTRAMODERN_GAME_STATE_PARTS_HPP__
#define __ULTRAMODERN_GAME_STATE_PARTS_HPP__

// Each file's part of game_state.hpp's copy.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>
#include <vector>

#include "ultramodern/ultra64.h"

namespace ultramodern::game_state {

template <typename T>
void put(std::vector<uint8_t>& to, const T& value) {
    static_assert(std::is_trivially_copyable_v<T>);
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(&value);
    to.insert(to.end(), bytes, bytes + sizeof(T));
}

template <typename T>
void take(const uint8_t*& from, T& value) {
    static_assert(std::is_trivially_copyable_v<T>);
    std::memcpy(&value, from, sizeof(T));
    from += sizeof(T);
}

// threadqueue.cpp
void copy_out_running_queue(std::vector<uint8_t>& to);
void put_back_running_queue(const uint8_t*& from);
// mesgqueue.cpp
void deliver_messages(RDRAM_ARG1);
void copy_out_messages(std::vector<uint8_t>& to);
void put_back_messages(const uint8_t*& from);
// events.cpp
void copy_out_events(std::vector<uint8_t>& to);
void put_back_events(const uint8_t*& from);
// timer.cpp
bool timers_used();
void copy_out_clock(std::vector<uint8_t>& to);
void put_back_clock(const uint8_t*& from);

} // namespace ultramodern::game_state

#endif
