#include "ultramodern/game_state.hpp"

#include "coroutine_threads.hpp"
#include "game_state_parts.hpp"
#include "ultramodern/coroutines.hpp"

namespace coroutines = ultramodern::coroutines;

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
    return at + size - from;
}
