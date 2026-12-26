#include "coroutine_threads.hpp"

#include <atomic>
#include <stdexcept>
#include <thread>

#include "ultramodern/coroutines.hpp"
#include "ultramodern/ultramodern.hpp"
#include "game_state_parts.hpp"

namespace coroutines = ultramodern::coroutines;

// threads.cpp's
extern thread_local bool is_game_thread;
extern thread_local PTR(OSThread) thread_self;
void run_thread_function(uint8_t* rdram, uint64_t addr, uint64_t sp, uint64_t arg);

namespace {

// Plain data, as a copy of the game's state holds it. An OSThread's context points at its thread here, which it does for
// as long as the thread lives; a thread's own OSThread is what says whether it still does.
struct Thread {
    bool used;
    PTR(OSThread) self;
    PTR(thread_func_t) entrypoint;
    PTR(void) arg;
    int coroutine;  // its own
    // Where it waits: its own, or another it runs the game's code on (a recomp's, for a game that switches stacks itself).
    int waits_on;
};
struct {
    Thread each[64];
    // The game restarts: the thread that runs is the last.
    bool ending;
} table;

uint8_t* game_rdram = nullptr;
std::atomic_bool host_thread_done = true;

Thread* thread_of(const OSThread* t) {
    return reinterpret_cast<Thread*>(t->context);
}

int next_in_line(RDRAM_ARG1) {
    if (table.ending) {
        return coroutines::host;
    }
    if (ultramodern::thread_queue_empty(PASS_RDRAM ultramodern::running_queue)) {
        throw std::runtime_error("No threads left to run!\n");
    }
    return thread_of(TO_PTR(OSThread, ultramodern::thread_queue_pop(PASS_RDRAM ultramodern::running_queue)))->waits_on;
}

void thread_main(void* which) {
    Thread* thread = static_cast<Thread*>(which);
    uint8_t* rdram = game_rdram;
    thread_self = thread->self;
    OSThread* self = TO_PTR(OSThread, thread_self);
    try {
        run_thread_function(PASS_RDRAM thread->entrypoint, self->sp, thread->arg);
    } catch (ultramodern::thread_terminated&) {
    }
    if (!table.ending) {
        self->context = nullptr;
    }
    thread->used = false;
    coroutines::end(next_in_line(PASS_RDRAM1));
}

} // namespace

void ultramodern::coroutine_threads::create(RDRAM_ARG PTR(OSThread) t_, OSId id, PTR(thread_func_t) entrypoint, PTR(void) arg, PTR(void) sp, OSPri pri) {
    game_rdram = rdram;
    Thread* free = nullptr;
    for (Thread& thread : table.each) {
        if (thread.used && thread.self == t_ && t_ != thread_self) {
            // Made again over one that was never destroyed, whose OSThread was all that could run it.
            coroutines::forget(thread.coroutine);
            thread.used = false;
        }
        if (!thread.used && free == nullptr) {
            free = &thread;
        }
    }
    if (free == nullptr) {
        throw std::runtime_error("Too many game threads!\n");
    }
    const int coroutine = coroutines::make(thread_main, free);
    *free = { true, t_, entrypoint, arg, coroutine, coroutine };

    OSThread* t = TO_PTR(OSThread, t_);
    t->next = NULLPTR;
    t->queue = NULLPTR;
    t->priority = pri;
    t->id = id;
    t->state = OSThreadState::STOPPED;
    t->sp = sp - 0x10; // Set up the first stack frame
    t->context = reinterpret_cast<UltraThreadContext*>(free);
}

void ultramodern::coroutine_threads::start_first(RDRAM_ARG PTR(OSThread) t) {
    host_thread_done = false;
    // It runs on past the end of the program's main, as the game's threads do when each has its own.
    std::thread{ [](int first) {
        ultramodern::set_native_thread_name("Game Threads");
        ultramodern::set_native_thread_priority(ultramodern::ThreadPriority::High);
        ::is_game_thread = true;
        coroutines::switch_to(first);
        table.ending = false;
        host_thread_done = true;
    }, thread_of(TO_PTR(OSThread, t))->waits_on }.detach();
}

void ultramodern::coroutine_threads::run(OSThread* to) {
    uint8_t* rdram = game_rdram;
    const PTR(OSThread) self = thread_self;
    thread_of(TO_PTR(OSThread, self))->waits_on = coroutines::current();
    coroutines::switch_to(thread_of(to)->waits_on);
    thread_self = self;
}

void ultramodern::coroutine_threads::destroy(OSThread* t) {
    // Nothing to unwind: what waits is the recompiled game and the runtime's own calls, which hold plain data.
    Thread* thread = thread_of(t);
    if (thread != nullptr) {
        coroutines::forget(thread->coroutine);
        thread->used = false;
        t->context = nullptr;
    }
}

void ultramodern::coroutine_threads::forget_others() {
    for (Thread& thread : table.each) {
        if (thread.used && thread.self != thread_self) {
            coroutines::forget(thread.coroutine);
            thread.used = false;
        }
    }
    table.ending = true;
}

bool ultramodern::coroutine_threads::done() {
    return host_thread_done;
}

void ultramodern::coroutine_threads::copy_out(std::vector<uint8_t>& to) {
    game_state::put(to, table);
    game_state::put(to, thread_self);
}

size_t ultramodern::coroutine_threads::put_back(const uint8_t* from) {
    game_state::take(from, table);
    game_state::take(from, thread_self);
    return sizeof(table) + sizeof(thread_self);
}
