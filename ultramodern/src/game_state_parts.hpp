#ifndef __ULTRAMODERN_GAME_STATE_PARTS_HPP__
#define __ULTRAMODERN_GAME_STATE_PARTS_HPP__

// Each file's part of game_state.hpp's copy.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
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

// The tasks the game started and still waits for: the RSP's, the graphics tasks the renderer hasn't finished, and how many
// graphics tasks' RSP and RDP dones haven't been sent yet. game_state.cpp counts them, those rsp::task_submitted is told
// of.
struct TasksLeft {
    int32_t rsp;
    int32_t graphics;
    int32_t graphics_sp;
    int32_t graphics_dp;
};
TasksLeft tasks_left();
// None is counted while the lock is held, so a done is sent and counted in one if its sender holds it.
[[nodiscard]] std::unique_lock<std::mutex> hold_tasks(TasksLeft& left);
void task_started(bool graphics);
[[nodiscard]] std::unique_lock<std::mutex> sp_done(bool rsp_task);
[[nodiscard]] std::unique_lock<std::mutex> dp_done();
void graphics_task_over();
void forget_tasks();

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
// The renderer reads nothing of RDRAM between the two: from the end of a put_back, whose caller then puts RDRAM back, to
// the end of the coroutines::aside() all of that ran in, where the renderer takes RDRAM as it is then.
void hold_renderer();
void let_renderer_go_on();
// timer.cpp
bool timers_used();
void copy_out_clock(std::vector<uint8_t>& to);
void put_back_clock(const uint8_t*& from);

} // namespace ultramodern::game_state

#endif
