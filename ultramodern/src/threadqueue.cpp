#include <cassert>
#include <cstdio>

#include "ultramodern/ultramodern.hpp"
#include "game_state_parts.hpp"

static PTR(OSThread) running_queue_impl = NULLPTR;

void ultramodern::game_state::copy_out_running_queue(std::vector<uint8_t>& to) {
    put(to, running_queue_impl);
}

void ultramodern::game_state::put_back_running_queue(const uint8_t*& from) {
    take(from, running_queue_impl);
}

static PTR(OSThread)* queue_to_ptr(RDRAM_ARG PTR(PTR(OSThread)) queue) {
    if (queue == ultramodern::running_queue) {
        return &running_queue_impl;
    }
    return TO_PTR(PTR(OSThread), queue);
}

void ultramodern::thread_queue_insert(RDRAM_ARG PTR(PTR(OSThread)) queue_, PTR(OSThread) toadd_) {
    PTR(OSThread)* cur = queue_to_ptr(PASS_RDRAM queue_);
    OSThread* toadd = TO_PTR(OSThread, toadd_); 
    // A thread already in the queue isn't put in again: that links it to itself, and every later walk of the queue
    // goes round for good, which hangs the game. osStartThread on a thread that isn't stopped does it without
    // ULTRAMODERN_LIBULTRA_THREAD_STOP; anything else that does is said once, so it can be found.
    for (PTR(OSThread) queued = *cur; queued != NULLPTR; queued = TO_PTR(OSThread, queued)->next) {
        if (queued == toadd_) {
            static bool reported = false;
            if (!reported) {
                reported = true;
                fprintf(stderr, "ultramodern: thread %d was put in a queue it was in already\n", toadd->id);
            }
            return;
        }
    }
    debug_printf("[Thread Queue] Inserting thread %d into queue 0x%08X\n", toadd->id, (uintptr_t)queue_);
    while (*cur && TO_PTR(OSThread, *cur)->priority > toadd->priority) {
        cur = &TO_PTR(OSThread, *cur)->next;
    }
    toadd->next = (*cur);
    toadd->queue = queue_;
    *cur = toadd_;

    debug_printf("  Contains:");
    cur = queue_to_ptr(PASS_RDRAM queue_);
    while (*cur) {
        debug_printf("%d (%d) ", TO_PTR(OSThread, *cur)->id, TO_PTR(OSThread, *cur)->priority);
        cur = &TO_PTR(OSThread, *cur)->next;
    }
    debug_printf("\n");
}

PTR(OSThread) ultramodern::thread_queue_pop(RDRAM_ARG PTR(PTR(OSThread)) queue_) {
    PTR(OSThread)* queue = queue_to_ptr(PASS_RDRAM queue_);
    PTR(OSThread) ret = *queue;
    *queue = TO_PTR(OSThread, ret)->next;
    TO_PTR(OSThread, ret)->queue = NULLPTR;
    debug_printf("[Thread Queue] Popped thread %d from queue 0x%08X\n", TO_PTR(OSThread, ret)->id, (uintptr_t)queue_);
    return ret;
}

bool ultramodern::thread_queue_remove(RDRAM_ARG PTR(PTR(OSThread)) queue_, PTR(OSThread) t_) {
    // osDestroyThread passes a thread that isn't stopped but is on no queue (one that ran and returned) with a null
    // queue: there is nothing to take it off, as upstream's loop never started for one.
    if (queue_ == NULLPTR) {
        return false;
    }
    debug_printf("[Thread Queue] Removing thread %d from queue 0x%08X\n", TO_PTR(OSThread, t_)->id, (uintptr_t)queue_);

    PTR(OSThread)* cur = queue_to_ptr(PASS_RDRAM queue_);
    while (*cur != NULLPTR) {
        OSThread* cur_thread = TO_PTR(OSThread, *cur);
        if (*cur == t_) {
            *cur = cur_thread->next;
            cur_thread->next = NULLPTR;
            return true;
        }
        cur = &cur_thread->next;
    }

    return false;
}

bool ultramodern::thread_queue_empty(RDRAM_ARG PTR(PTR(OSThread)) queue_) {
    PTR(OSThread)* queue = queue_to_ptr(PASS_RDRAM queue_);
    return *queue == NULLPTR;
}

PTR(OSThread) ultramodern::thread_queue_peek(RDRAM_ARG PTR(PTR(OSThread)) queue_) {
    PTR(OSThread)* queue = queue_to_ptr(PASS_RDRAM queue_);
    return *queue;
}
