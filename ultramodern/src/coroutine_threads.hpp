#ifndef __ULTRAMODERN_COROUTINE_THREADS_HPP__
#define __ULTRAMODERN_COROUTINE_THREADS_HPP__

// The game's threads as coroutines (ultramodern/coroutines.hpp), for threads.cpp to call in a game that has them so.

#include <cstddef>
#include <cstdint>
#include <vector>

#include "ultramodern/ultra64.h"

namespace ultramodern::coroutine_threads {

// osCreateThread.
void create(RDRAM_ARG PTR(OSThread) t, OSId id, PTR(thread_func_t) entrypoint, PTR(void) arg, PTR(void) sp, OSPri pri);
// The first thread the game starts, from its entrypoint: starts the host thread that runs them all from then on.
void start_first(RDRAM_ARG PTR(OSThread) t);
// Gives the turn to `to` and returns when the calling thread gets its next.
void run(RDRAM_ARG OSThread* to);
// Another thread's, which isn't running.
void destroy(OSThread* t);

// For a restart: forgets every thread but the calling one, which must end next. The host thread is done when it has.
void forget_others();
bool done();

// What a copy of the game's state holds of this file's.
void copy_out(std::vector<uint8_t>& to);
size_t put_back(const uint8_t* from);

} // namespace ultramodern::coroutine_threads

#endif
