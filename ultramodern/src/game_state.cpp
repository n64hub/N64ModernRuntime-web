#include "ultramodern/game_state.hpp"

#include "coroutine_threads.hpp"
#include "game_state_parts.hpp"
#include "ultramodern/coroutines.hpp"

namespace coroutines = ultramodern::coroutines;

static ultramodern::game_state::TasksLeft left{};
// Taken before the events' message mutex.
static std::mutex left_mutex;

static std::unique_lock<std::mutex> count_done(int32_t& count) {
    std::unique_lock lock{ left_mutex };
    // One nobody told of may be done too (a game's own osSpTaskStartGo).
    if (count > 0) {
        count--;
    }
    return lock;
}

ultramodern::game_state::TasksLeft ultramodern::game_state::tasks_left() {
    std::lock_guard lock{ left_mutex };
    return left;
}

std::unique_lock<std::mutex> ultramodern::game_state::hold_tasks(TasksLeft& left_) {
    std::unique_lock lock{ left_mutex };
    left_ = left;
    return lock;
}

void ultramodern::game_state::task_started(bool graphics) {
    std::lock_guard lock{ left_mutex };
    if (graphics) {
        left.graphics++;
        left.graphics_sp++;
        left.graphics_dp++;
    } else {
        left.rsp++;
    }
}

std::unique_lock<std::mutex> ultramodern::game_state::sp_done(bool rsp_task) {
    return count_done(rsp_task ? left.rsp : left.graphics_sp);
}

std::unique_lock<std::mutex> ultramodern::game_state::dp_done() {
    return count_done(left.graphics_dp);
}

void ultramodern::game_state::graphics_task_over() {
    count_done(left.graphics);
}

void ultramodern::game_state::forget_tasks() {
    std::lock_guard lock{ left_mutex };
    left = {};
}

bool ultramodern::game_state::possible() {
    return coroutines::enabled() && !timers_used();
}

void ultramodern::game_state::copy_out(std::vector<uint8_t>& to) {
    copy_out_running_queue(to);
    copy_out_events(to);
    copy_out_messages(to);
    copy_out_clock(to);
    coroutine_threads::copy_out(to);
    std::vector<uint8_t> stacks;
    coroutines::copy_out(stacks);
    put(to, stacks.size());
    to.insert(to.end(), stacks.begin(), stacks.end());
}

size_t ultramodern::game_state::put_back(const uint8_t* from) {
    const uint8_t* at = from;
    put_back_running_queue(at);
    put_back_events(at);  // which drops every message there is
    put_back_messages(at);
    put_back_clock(at);
    at += coroutine_threads::put_back(at);
    size_t size;
    take(at, size);
    coroutines::put_back(at, size);
    hold_renderer();
    return at + size - from;
}
