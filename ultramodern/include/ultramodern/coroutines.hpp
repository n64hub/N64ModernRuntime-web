#ifndef __ULTRAMODERN_COROUTINES_HPP__
#define __ULTRAMODERN_COROUTINES_HPP__

// Coroutines on stacks at fixed addresses, whose whole state can be copied out and put back later: what the game's threads
// run on, instead of a host thread each, in a recomp that asks for it (request, below), so that it can take the game back
// to where it was. A thread of the host's that waits in the middle of a function can't be put back; here a waiting thread
// is the used bytes of its stack and where in them it stopped.
//
// One host thread runs them all, one at a time, and only it may call what is below unless it says otherwise. Windows and
// Linux on x86-64, built with Clang or GCC; anywhere else supported() is false and nothing here is to be called.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace ultramodern::coroutines {

bool supported();

// Whether the game's threads are to be coroutines from the game's next start or restart on. Any thread.
void request(bool on);
// Whether they are in the game that runs now. Any thread.
bool enabled();
// The runtime's, as a game starts or restarts: takes up what was requested.
void begin_game();

// Coroutines are numbered from 0. This one stands for the host thread's own stack, which switched to the first.
constexpr int host = -1;
constexpr int most = 255;
constexpr size_t stack_size = 1024 * 1024;

// A new coroutine, which calls entry(arg) the first time it is switched to, with the FPU as a new thread has it. The entry
// must not return or throw, but call end(). Aborts the program if there are too many.
int make(void (*entry)(void*), void* arg);
int current();
// Runs `to` until something switches back to this one.
void switch_to(int to);
// Ends the running coroutine and goes on in `to`.
[[noreturn]] void end(int to);
// Ends one that isn't running without unwinding its stack: for one that waits in code that holds nothing to destroy, which
// recompiled code is.
void forget(int which);

// Runs f(arg) on a stack of its own while every coroutine waits, the one that calls this included, so that f can copy them
// all out or put them back. Goes on in the coroutine that called this, or, after a put_back, in the one that called it when
// that copy was made: from there this returns a second time, on a stack that is as it was then.
void aside(void (*f)(void*), void* arg);
// Both only from aside's f. A copy is good for as long as the program runs, whatever has started or ended since, as long
// as put_back isn't called on another host thread than copy_out was (a game's restart changes it).
void copy_out(std::vector<uint8_t>& to);
void put_back(const uint8_t* from, size_t size);

} // namespace ultramodern::coroutines

#endif
