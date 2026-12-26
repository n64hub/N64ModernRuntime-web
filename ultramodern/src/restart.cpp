// A game's restart (librecomp's recomp::restart_game): its threads end, and what the runtime holds for it goes back to what
// it was before the game started. Here rather than beside what each resets, as recomps' own patches change those files.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <vector>

#include "ultramodern/ultra64.h"
#include "ultramodern/coroutines.hpp"
#include "ultramodern/ultramodern.hpp"
#include "coroutine_threads.hpp"

extern std::atomic_bool exited;
// threads.cpp's
extern thread_local bool is_game_thread;

// The turn of every game thread that has a host thread.
static std::mutex turns_mutex;
static std::condition_variable turns_changed;
static std::vector<UltraThreadContext::Turn*> turns;
static uint8_t* game_rdram = nullptr;

// The calling thread's OSThread loses its host thread, as osDestroyThread takes it, so threads.cpp's _thread_func neither
// starts the thread nor runs another after it.
static void leave_thread(RDRAM_ARG1) {
    if (ultramodern::this_thread() != NULLPTR) {
        TO_PTR(OSThread, ultramodern::this_thread())->context = nullptr;
    }
}

UltraThreadContext::Turn::Turn() {
    std::lock_guard lock{ turns_mutex };
    turns.push_back(this);
}

UltraThreadContext::Turn::~Turn() {
    std::lock_guard lock{ turns_mutex };
    turns.erase(std::remove(turns.begin(), turns.end(), this), turns.end());
    turns_changed.notify_all();
}

void UltraThreadContext::Turn::wait() {
    LightweightSemaphore::wait();
    if (ended) {
        leave_thread(game_rdram);
        throw ultramodern::thread_terminated{};
    }
}

void ultramodern::end_game_threads(RDRAM_ARG1) {
    std::lock_guard lock{ turns_mutex };
    game_rdram = rdram;
    leave_thread(PASS_RDRAM1);
    while (!thread_queue_empty(PASS_RDRAM running_queue)) {
        thread_queue_pop(PASS_RDRAM running_queue);
    }
    if (coroutines::enabled()) {
        coroutine_threads::forget_others();
    }
    // One game thread runs at a time, this one, so every other waits for its turn.
    for (UltraThreadContext::Turn* turn : turns) {
        turn->ended = true;
    }
    for (UltraThreadContext::Turn* turn : turns) {
        turn->signal();
    }
}

bool ultramodern::wait_for_game_threads_ended() {
    std::unique_lock lock{ turns_mutex };
    // The thread that deletes the contexts stops as the program quits.
    while (!turns_changed.wait_for(lock, std::chrono::milliseconds{ 10 }, []() { return turns.empty() && coroutine_threads::done(); })) {
        if (exited) {
            return false;
        }
    }
    return true;
}

bool ultramodern::reset_game_state() {
    clear_timers();
    if (!reset_events()) {
        return false;
    }
    // Last: the threads above sent some of these.
    clear_external_messages();
    return true;
}

void ultramodern::set_restart_thread() {
    ::is_game_thread = true;
    coroutines::begin_game();
}
