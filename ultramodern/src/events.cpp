#include <thread>
#include <atomic>
#include <chrono>
#include <cinttypes>
#include <variant>
#include <unordered_map>
#include <utility>
#include <mutex>
#include <queue>
#include <cstring>

#include "blockingconcurrentqueue.h"

#include "ultramodern/ultra64.h"
#include "ultramodern/ultramodern.hpp"
#include "ultramodern/extensions.h"

#include "ultramodern/rsp.hpp"
#include "ultramodern/renderer_context.hpp"
#include "ultramodern/game_state.hpp"
#include "game_state_parts.hpp"

static ultramodern::events::callbacks_t events_callbacks{};

void ultramodern::events::set_callbacks(const ultramodern::events::callbacks_t& callbacks) {
    events_callbacks = callbacks;
}

struct SpTaskAction {
    OSTask task;
};

struct ScreenUpdateAction {
    ultramodern::renderer::ViRegs regs;
};

struct UpdateConfigAction {
};

struct DummyWorkloadAction {
    int32_t fb_address;
};

struct PrepareForGameAction {
    moodycamel::LightweightSemaphore* done;
    // Set where a copy of the game's state is being put back instead (ultramodern::game_state::hold_renderer): the graphics
    // thread waits for its RDRAM, then has the renderer take it as it is, with these (RendererContext::rdram_put_back). No
    // action of its own: several games add theirs to the line below, which a change of it here would meet.
    const uint32_t (*put_back_shown)[2] = nullptr;
};

using Action = std::variant<SpTaskAction, ScreenUpdateAction, UpdateConfigAction, DummyWorkloadAction, PrepareForGameAction>;

struct ViState {
    const OSViMode* mode = nullptr;
    PTR(void) framebuffer;
    PTR(OSMesg) mq;
    OSMesg msg;
    uint32_t state;
    uint32_t control;
    int retrace_count = 1;
};

#define VI_STATE_BLACK 0x20
#define VI_STATE_REPEATLINE 0x40

// The graphics thread's actions, taken in the order they were queued, whichever thread queued them. A moodycamel queue
// keeps one thread's order only: each thread queues into a list of its own, and a dequeue takes from the list that
// holds the most. The VI thread queues its ScreenUpdateAction for the framebuffer it showed before it moves on to the
// next one, and a game then draws its next frame into that framebuffer: its graphics task could run first, and the
// screen showed the framebuffer with the next frame's first lists drawn into it (Mario Party 1's flash of a new scene
// before its star wipe opens, 9 presents in 12,225 on a busy host). Every thread queues through one producer token.
struct ActionQueue : moodycamel::BlockingConcurrentQueue<Action> {
    moodycamel::ProducerToken token{ *this };
    std::mutex mutex;

    ActionQueue() {}

    bool enqueue(Action action) {
        std::lock_guard lock{ mutex };
        return BlockingConcurrentQueue::enqueue(token, std::move(action));
    }

    // set_present_at_swap: a swap queues the screen update for the framebuffer it swaps in (enqueue_at_swap), and the
    // VI after it queues none for the same registers. Two updates for one frame a VI apart had RT64 present one of them
    // in place of the other, and frames went unshown.
    ultramodern::renderer::ViRegs swap_regs;
    bool swap_regs_queued = false;

    bool enqueue(ScreenUpdateAction action) {
        std::lock_guard lock{ mutex };
        const bool queued_at_swap = swap_regs_queued && (std::memcmp(&swap_regs, &action.regs, sizeof(swap_regs)) == 0);
        swap_regs_queued = false;
        return queued_at_swap || BlockingConcurrentQueue::enqueue(token, Action{ action });
    }

    bool enqueue_at_swap(ScreenUpdateAction action) {
        std::lock_guard lock{ mutex };
        swap_regs = action.regs;
        swap_regs_queued = true;
        return BlockingConcurrentQueue::enqueue(token, Action{ action });
    }
};

static struct {
    struct {
        std::thread thread;
        int cur_state;
        int field;
        ViState states[2];
        ultramodern::renderer::ViRegs regs;
        ultramodern::renderer::ViRegs update_screen_regs;

        ViState* get_next_state() {
            return &states[cur_state ^ 1];
        }
        ViState* get_cur_state() {
            return &states[cur_state];
        }
        // update_vi is called by a swap on the game's thread too (set_present_at_swap), not only by the VI thread, and a
        // restart writes both states (reset_events).
        std::mutex update_mutex;

        void update_vi() {
            std::lock_guard update_lock{ update_mutex };
            ViState* next_state = get_next_state();
            const OSViMode* next_mode = next_state->mode;
            if (next_mode == nullptr) {
                // Skip the update if the next mode hasn't been set yet.
                return;
            }

            const OSViCommonRegs* common_regs = &next_mode->comRegs;
            const OSViFieldRegs* field_regs = &next_mode->fldRegs[field];
            PTR(void) framebuffer = osVirtualToPhysical(next_state->framebuffer);
            PTR(void) origin = framebuffer + field_regs->origin;

            // Process the VI state flags.
            uint32_t hStart = common_regs->hStart;
            if (next_state->state & VI_STATE_BLACK) {
                hStart = 0;
            }

            uint32_t yScale = field_regs->yScale;
            if (next_state->state & VI_STATE_REPEATLINE) {
                yScale = 0;
                origin = framebuffer;
            }

            // TODO implement osViFade

            // Update VI registers.
            regs.VI_ORIGIN_REG = origin;
            regs.VI_WIDTH_REG = common_regs->width;
            regs.VI_TIMING_REG = common_regs->burst;
            regs.VI_V_SYNC_REG = common_regs->vSync;
            regs.VI_H_SYNC_REG = common_regs->hSync;
            regs.VI_LEAP_REG = common_regs->leap;
            regs.VI_H_START_REG = hStart;
            regs.VI_V_START_REG = field_regs->vStart; // TODO implement osViExtendVStart
            regs.VI_V_BURST_REG = field_regs->vBurst;
            regs.VI_INTR_REG = field_regs->vIntr;
            regs.VI_X_SCALE_REG = common_regs->xScale; // TODO implement osViSetXScale
            regs.VI_Y_SCALE_REG = yScale; // TODO implement osViSetYScale
            regs.VI_STATUS_REG = next_state->control;
            
            // Swap VI states.
            cur_state ^= 1;
            *get_next_state() = *get_cur_state();
        }
    } vi;
    struct {
        std::thread gfx_thread;
        std::thread task_thread;
        PTR(OSMesgQueue) mq = NULLPTR;
        OSMesg msg = (OSMesg)0;
    } sp;
    struct {
        PTR(OSMesgQueue) mq = NULLPTR;
        OSMesg msg = (OSMesg)0;
    } dp;
    struct {
        PTR(OSMesgQueue) mq = NULLPTR;
        OSMesg msg = (OSMesg)0;
    } ai;
    struct {
        PTR(OSMesgQueue) mq = NULLPTR;
        OSMesg msg = (OSMesg)0;
    } si;
    // The same message queue may be used for multiple events, so share a mutex for all of them
    std::mutex message_mutex;
    uint8_t* rdram;
    ActionQueue action_queue{};
    moodycamel::BlockingConcurrentQueue<OSTask*> sp_task_queue{};
    moodycamel::ConcurrentQueue<OSThread*> deleted_threads{};
    // A restart's (reset_events): queued as a task once the game queues no more, and what the two threads signal.
    OSTask last_sp_task{};
    moodycamel::LightweightSemaphore sp_tasks_done{};
    moodycamel::LightweightSemaphore lists_done{};
} events_context{};

ultramodern::renderer::ViRegs* ultramodern::renderer::get_vi_regs() {
    return &events_context.vi.update_screen_regs;
}

extern "C" void osSetEventMesg(RDRAM_ARG OSEvent event_id, PTR(OSMesgQueue) mq_, OSMesg msg) {
    std::lock_guard lock{ events_context.message_mutex };

    switch (event_id) {
        case OS_EVENT_SP:
            events_context.sp.msg = msg;
            events_context.sp.mq = mq_;
            break;
        case OS_EVENT_DP:
            events_context.dp.msg = msg;
            events_context.dp.mq = mq_;
            break;
        case OS_EVENT_AI:
            events_context.ai.msg = msg;
            events_context.ai.mq = mq_;
            break;
        case OS_EVENT_SI:
            events_context.si.msg = msg;
            events_context.si.mq = mq_;
    }
}

extern "C" void osViSetEvent(RDRAM_ARG PTR(OSMesgQueue) mq_, OSMesg msg, u32 retrace_count) {
    std::lock_guard lock{ events_context.message_mutex };
    ViState* next_state = events_context.vi.get_next_state();
    next_state->mq = mq_;
    next_state->msg = msg;
    next_state->retrace_count = retrace_count;
}

uint64_t total_vis = 0;


extern std::atomic_bool exited;

// ultramodern::game_state::hold_renderer's: the graphics thread waits, and RDRAM is back. holding_renderer is the game
// threads' alone.
static moodycamel::LightweightSemaphore renderer_held;
static moodycamel::LightweightSemaphore rdram_is_back;
static bool holding_renderer = false;
static uint32_t put_back_shown[2];

#if defined(__EMSCRIPTEN_PTHREADS__)
#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <emscripten/emscripten.h>
#include <emscripten/html5.h>
#include <emscripten/proxying.h>
#include <emscripten/threading.h>

// On a page the VI thread's timed sleep can end long after the VI's time: in Firefox on Windows every timed wait off the
// page's thread ends on the system timer's tick (15.6 ms unless the browser's process asks for a finer one), so VIs came
// 15.6 or 31.2 ms apart instead of 16.7. RT64 reads a game's rate from how many VIs each of its frames was shown for,
// and from those it read GoldenEye, a new frame at nearly every VI, as a game at 30 about 5 times a second, made two
// presents of each of those frames, and presented 63-64 a second on a 60 Hz display. So where a timed wait ends late,
// the VI thread waits for the browser's animation frames, whose futex wake comes at once, and a VI comes at the first
// frame less than half a VI before its time: on a 60 Hz display every VI is a frame apart. A timed wait to the VI's time
// stays as the fallback, for a page whose frames have stopped (hidden). And no VI comes less than half a VI after the
// last: where frames are missed or themselves come on the timer's tick, a VI could end late on the tick and the next on a
// frame 0-2 ms behind it. A game whose scheduler looks for a sound task once a retrace starts none at the second of such
// a pair, and nothing makes that sound up: Mario Party 3 lost a fifth of its sound with a quarter of its VIs so. A VI
// already due when the VI thread gets to it still comes at once (vi_sleep_until()).
// Elsewhere (Chrome, a finer timer) the VI thread sleeps as before.
// It sits up here, apart from vi_thread_func, because a recomp's own patch to the VI thread adds its state just above
// that function (CBFD-Recompiled's remaining_retraces), and a block there kept such a patch from applying.
namespace {
    // Whether a timed wait off the page's thread ends late, judged as plume's timedWaitsEndLate() judges it: first three
    // waits of 100 us, late if the shortest took more than 4 ms, then while that judged them on time the VI thread's own
    // (vi_wait_ended()). A page's waits can turn as it plays: in Firefox 158 on a desktop the same page's ended 140 ms past
    // their time in its launcher and 0.1 ms past it once its game ran, or stayed late all through.
    bool vi_late = false;

    bool vi_waits_end_late() {
        [[maybe_unused]] static const bool measured = []() {
            uint32_t futex = 0;
            double shortest = 1e9;
            for (int i = 0; i < 3; i++) {
                const double start = emscripten_get_now();
                emscripten_futex_wait(&futex, 0, 0.1);
                shortest = std::min(shortest, emscripten_get_now() - start);
            }

            vi_late = shortest > 4.0;
            return true;
        }();

        return vi_late;
    }

    // A timed wait of the VI thread's that ended over_ms past its time: waits judged on time turn late once most of those
    // in each of 10 seconds in a row ended more than 4 ms past their time, and stay late, as plume's timedWaitEnded()
    // judges the present thread's.
    void vi_wait_ended(double over_ms) {
        static double second_start = 0.0;
        static uint32_t second_waits = 0;
        static uint32_t second_late_waits = 0;
        static uint32_t late_seconds = 0;
        const double now = emscripten_get_now();
        if (second_start == 0.0) {
            second_start = now;
        }

        second_waits++;
        second_late_waits += (over_ms > 4.0) ? 1 : 0;
        if ((now - second_start) < 1000.0) {
            return;
        }

        late_seconds = ((second_late_waits * 2) > second_waits) ? (late_seconds + 1) : 0;
        second_start = now;
        second_waits = 0;
        second_late_waits = 0;
        if (late_seconds >= 10) {
            vi_late = true;
            fprintf(stderr, "ultramodern: most of the VI thread's timed waits ended over 4 ms late for 10 s, so VIs come on the browser's animation frames from now on\n");
        }
    }

    // The browser's animation frames, counted on the page's thread: a futex woken at each. Only the count crosses
    // threads: the VI thread times a frame by when its wake reaches it, since a time read on the page's thread and one
    // read on another don't agree in Firefox (each context's own performance.timeOrigin), and comparing them sent VIs
    // 1,500-1,800 a second. Firefox also calls back 0.1-5 ms after a frame now and then, which isn't a frame of the display.
    std::atomic<uint32_t> vi_frame_serial{ 0 };

    bool vi_animation_frame(double, void*) {
        static double last = 0.0;
        const double now = emscripten_get_now();
        if ((now - last) >= 5.0) {
            last = now;
            vi_frame_serial++;
            emscripten_futex_wake(&vi_frame_serial, INT_MAX);
        }

        return true;
    }

    void vi_start_frames(void*) {
        emscripten_request_animation_frame_loop(vi_animation_frame, nullptr);
    }

    // Holds the VI thread until about the given time, ending on the first animation frame to come less than half a VI
    // before it, or at the time if none comes by then, but not less than half a VI after the last VI it ended. A VI
    // already due as this is called still comes at once: delay_vis() moved it there (a game's fast-forward), or the
    // thread was held. How long it has been due can't be told here: the VI thread's loop makes an overdue time now.
    // False where a timed wait ends on time, and the caller sleeps itself.
    // While timed waits are judged on time it first waits up to 100 us for a frame, no longer than the caller's own sleep
    // would have taken, and judges that wait if it ended on its time (vi_wait_ended()): a frame's wake says nothing of
    // the timer.
    bool vi_sleep_until(const std::chrono::high_resolution_clock::time_point& time_point) {
        if (!vi_waits_end_late() && ((time_point - std::chrono::high_resolution_clock::now()) > std::chrono::microseconds(500))) {
            const double start = emscripten_get_now();
            if (emscripten_futex_wait(&vi_frame_serial, vi_frame_serial, 0.1) == -ETIMEDOUT) {
                vi_wait_ended(emscripten_get_now() - start - 0.1);
            }
        }

        if (!vi_waits_end_late()) {
            return false;
        }

        // Recomps' own patches change the VI rate in the lines below, so half a VI is from there to the end.
        static double last_vi = 0.0;
        const bool already_due = time_point <= std::chrono::high_resolution_clock::now();
        [[maybe_unused]] static const bool started = []() {
            emscripten_proxy_async(emscripten_proxy_get_system_queue(), emscripten_main_runtime_thread_id(), vi_start_frames, nullptr);
            fprintf(stderr, "ultramodern: timed waits end late on this page, so VIs come on the browser's animation frames\n");
            return true;
        }();

        const double end = emscripten_get_now() + std::chrono::duration<double, std::milli>(time_point - std::chrono::high_resolution_clock::now()).count();
        const double from = end - 1000.0 / (2 * 60 * ultramodern::get_speed_multiplier());
        uint32_t serial = vi_frame_serial;
        for (;;) {
            const double now = emscripten_get_now();
            const uint32_t current = vi_frame_serial;
            const double spaced = already_due ? now : (last_vi + (end - from));
            if ((now >= spaced) && ((now >= end) || ((current != serial) && (now >= from)))) {
                last_vi = now;
                return true;
            }

            serial = current;
            emscripten_futex_wait(&vi_frame_serial, serial, std::max(end, spaced) - now);
        }
    }
}
#endif

#if ULTRAMODERN_VIS_WAIT_FOR_RENDERER
// The VI thread sends no VI while the graphics thread has spent more than a few VIs on one action. The thread tells the
// game its RSP task is done before the renderer reads the list (gfx_thread_func), and a console's RSP has read it a few
// ms later, so a game can step its logic every VI whatever its lists do: Paper Mario's runs before it checks how many
// tasks are pending, which holds back only its drawing. On a page the renderer's thread can stop for seconds in one
// list, waiting for a readback while the browser builds pipelines (Firefox builds them in line with the device, 4-10 s
// for a section of the prebuilt shader list). Paper Mario's attract demo went on to its next map in that time, and the
// list the renderer was still reading pointed at what the map's load had put there since: a function pointer read
// 0x00010001 and the page trapped, or it trapped in malloc, or it stopped drawing. Held, the game sees the stall as a
// console would never show it, one long VI.
// A stall is two VIs, not six: a page whose every list took about 100 ms left the game six VIs behind each one. In
// Firefox, its tab hidden on a busy host, Paper Mario's lists took 50-230 ms each (its render to RAM's readbacks waiting
// on the page's thread), the game stepped its logic three times behind each, and as its intro story handed over to the
// attract demo it freed what the list in hand pointed at: it trapped in its heap allocator, the free list corrupt, or
// stopped drawing for good, 4-6 s after the hide in 3 plays of 3. Held after two VIs, as a console's RDP is done with a
// list a VI or two after it starts, it came through and went on into the demo.
// Nor once the renderer has told the game the list in hand is done (renderer::rdp_done): it reads nothing more of RDRAM
// for it, and what is left is its own work, the wait for a busy GPU included. Held there, the game's clock stopped for
// nothing, and its sound with it, which nothing makes up afterwards: Rush 2049's page in Firefox, uncapped and its tab
// hidden, held its VIs 91-105 times a play (9.5-11.9 s in all) and its sound ran 238,000-253,000 frames short, most of
// it through a 5 s wait for a section's prebuilt shaders as its attract race starts; lifted at the RDP's done, it held 4
// times (only before its sound starts) and lost none.
// Both sides touch only lines a game fork's own patches to this file leave alone (DKR-R-web's rewrite the VI messages'
// block and the graphics thread's actions).
namespace {
    // The graphics thread's turns of its loop: waiting for an action, it comes round every 1 ms (a timed wait's tick in
    // Firefox, 15.6 ms). A count, not a time: a time read on one thread and one read on another don't agree on a page
    // in Firefox (each worker's own performance.timeOrigin), so only the VI thread's own clock times it.
    std::atomic<uint32_t> renderer_loop_turns{ 0 };

    // Two VIs: a list or screen update takes a few ms. The VI thread looks once a VI, so a game gets two or three VIs of
    // an action before the hold. Over a timed wait's tick in Firefox (15.6 ms), so an idle thread isn't taken for one.
    constexpr std::chrono::milliseconds renderer_stall_limit{ 30 };

    // Whether the graphics thread has made no turn for renderer_stall_limit, as the VI thread (its only caller) has seen.
    // None before its loop's first turn.
    bool renderer_stalled() {
        static uint32_t seen_turns = 0;
        static std::chrono::steady_clock::time_point seen_time{};
        const uint32_t turns = renderer_loop_turns.load();
        const auto now = std::chrono::steady_clock::now();
        if ((turns == 0) || (turns != seen_turns) || ultramodern::renderer::rdp_done_pending()) {
            seen_turns = turns;
            seen_time = now;
            return false;
        }

        return (now - seen_time) > renderer_stall_limit;
    }
}
#endif

extern moodycamel::LightweightSemaphore graphics_shutdown_ready;

void set_dummy_vi(bool odd);

void vi_thread_func() {
    ultramodern::set_native_thread_name("VI Thread");
    // This thread should be prioritized over every other thread in the application, as it's what allows
    // the game to generate new audio and gfx lists.
    ultramodern::set_native_thread_priority(ultramodern::ThreadPriority::Critical);
    using namespace std::chrono_literals;

    int remaining_retraces = 1;

    while (!exited) {
        // Determine the next VI time (more accurate than adding 16ms each VI interrupt)
        auto next = ultramodern::get_start() + (total_vis * 1000000us) / (60 * ultramodern::get_speed_multiplier());
        //if (next > std::chrono::high_resolution_clock::now()) {
        //    printf("Sleeping for %" PRIu64 " us to get from %" PRIu64 " us to %" PRIu64 " us \n",
        //        (next - std::chrono::high_resolution_clock::now()) / 1us,
        //        (std::chrono::high_resolution_clock::now() - events_context.start) / 1us,
        //        (next - events_context.start) / 1us);
        //} else {
        //    printf("No need to sleep\n");
        //}
        // Detect if there's more than a second to wait and wait a fixed amount instead for the next VI if so, as that usually means the system clock went back in time.
        if (std::chrono::floor<std::chrono::seconds>(next - std::chrono::high_resolution_clock::now()) > 1s) {
            // printf("Skipping the next VI wait\n");
            next = std::chrono::high_resolution_clock::now();
        }
#if ULTRAMODERN_VIS_WAIT_FOR_RENDERER
        // No VI while the graphics thread is stalled in one action (renderer_stalled()); the next comes once it isn't.
        while (renderer_stalled() && !exited) {
            std::this_thread::sleep_for(1ms);
        }
#endif
#if defined(__EMSCRIPTEN_PTHREADS__)
        // A VI that ended on a frame leaves the timed wait below nothing to wait for. That wait stays where it was, so
        // a recomp's own patches to this loop still apply.
        const bool vi_on_frame = vi_sleep_until(next);
        if (vi_on_frame) {
            next = std::chrono::high_resolution_clock::now();
        }
#endif
        ultramodern::sleep_until(next);
        auto time_now = ultramodern::time_since_start();
        // Calculate how many VIs have passed
        uint64_t new_total_vis = (time_now * (60 * ultramodern::get_speed_multiplier()) / 1000ms) + 1;
#if defined(__EMSCRIPTEN_PTHREADS__)
        // A VI that ended on a frame before its time is that VI all the same: counted from the time, it would be the one
        // before it again, sent a second time at the next frame (VIs came 64-91 a second).
        if (vi_on_frame) {
            new_total_vis = std::max(new_total_vis, total_vis + 1);
        }
#endif
        if (new_total_vis > total_vis + 1) {
            //printf("Skipped % " PRId64 " frames in VI interupt thread!\n", new_total_vis - total_vis - 1);
        }
        total_vis = new_total_vis;

        // Before the game starts, a VI sends its dummy frame only once the graphics thread has taken the last one. That
        // thread can be slower than the VIs (a busy graphics card, a display under 60 Hz), and nothing else holds them back
        // here as a game's own frames do: the frames piled up, and a change of the settings, queued behind them, came later
        // the longer the launcher had been open (17 s after the press, in a launcher open for half a minute).
        if (!ultramodern::is_game_started() && (events_context.action_queue.size_approx() != 0)) {
            if (events_callbacks.vi_callback != nullptr) {
                events_callbacks.vi_callback();
            }
            total_vis = ultramodern::vi_delay_count(total_vis);
            continue;
        }

        // If the game hasn't started yet, set a dummy VI mode and origin.
        if (!ultramodern::is_game_started()) {
            static bool odd = false;
            set_dummy_vi(odd);
            odd = !odd;

            events_context.action_queue.enqueue(DummyWorkloadAction{events_context.vi.get_next_state()->framebuffer});
        }

#if ULTRAMODERN_SCREEN_UPDATE_AFTER_VI
        // The screen update shows the framebuffer this VI swaps in, queued right behind the workloads that drew it and
        // before the next frame's. Queued before the swap, it showed the one swapped in at the VI before: a VI late, after
        // the next frame's first workloads, where RT64_GAME_FRAME_WORKLOADS ends a game frame at its framebuffer's present.
        events_context.vi.update_vi();
        events_context.action_queue.enqueue(ScreenUpdateAction{ events_context.vi.regs });
#else
        // Queue a screen update for the graphics thread with the current VI register state.
        // Doing this before the VI update is equivalent to updating the screen after the previous frame's scanout finished.
        events_context.action_queue.enqueue(ScreenUpdateAction{ events_context.vi.regs });

        // Update VI registers and swap VI modes.
        events_context.vi.update_vi();
#endif

        // If the game has started, handle sending VI and AI events.
        if (ultramodern::is_game_started()) {
            remaining_retraces--;
            
            std::lock_guard lock{ events_context.message_mutex };
            ViState* cur_state = events_context.vi.get_cur_state();
            if (remaining_retraces == 0) {
                if (cur_state->mq != NULLPTR) {
                    // Send a message to the VI queue, and do not set it to be requeued if the queue was full.
                    // The worst case scenario is that the game misses a VI message and has to wait a little longer for the next. 
                    ultramodern::enqueue_external_message_src(cur_state->mq, cur_state->msg, false, ultramodern::EventMessageSource::Vi);
                }
                remaining_retraces = cur_state->retrace_count;
            }
            if (events_context.ai.mq != NULLPTR) {
                // Send a message to the VI queue, and do not set it to be requeued if the queue was full for the same reason as the VI message above.
                ultramodern::enqueue_external_message_src(events_context.ai.mq, events_context.ai.msg, false, ultramodern::EventMessageSource::Ai);
            }
        }

        if (events_callbacks.vi_callback != nullptr) {
            events_callbacks.vi_callback();
        }

        // This VI's count on the clock delay_vis() moved: the next one's time, and its count, with it.
        total_vis = ultramodern::vi_delay_count(total_vis);
    }
}

void sp_complete() {
#if ULTRAMODERN_YIELDS_END_QUEUED_GRAPHICS
    // A graphics task's RSP done went already if a yield was asked of it while it waited (rsp::yield_asked).
    if ((std::this_thread::get_id() == events_context.sp.gfx_thread.get_id()) && !ultramodern::rsp::graphics_sp_due()) {
        return;
    }
#endif
    const auto counted = ultramodern::game_state::sp_done(std::this_thread::get_id() == events_context.sp.task_thread.get_id());

    uint8_t* rdram = events_context.rdram;
    std::lock_guard lock{ events_context.message_mutex };
    ultramodern::enqueue_external_message_src(events_context.sp.mq, events_context.sp.msg, false, ultramodern::EventMessageSource::Sp);
}

void dp_complete() {
    // Sent already if the renderer sent it before send_dl returned (ultramodern::renderer::rdp_done).
    if (ultramodern::renderer::take_rdp_done()) {
        return;
    }
    const auto counted = ultramodern::game_state::dp_done();

    uint8_t* rdram = events_context.rdram;
    std::lock_guard lock{ events_context.message_mutex };
    ultramodern::enqueue_external_message_src(events_context.dp.mq, events_context.dp.msg, false, ultramodern::EventMessageSource::Dp);
}

void task_thread_func(uint8_t* rdram, moodycamel::LightweightSemaphore* thread_ready) {
    ultramodern::set_native_thread_name("SP Task Thread");
    ultramodern::set_native_thread_priority(ultramodern::ThreadPriority::Normal);

    // Notify the caller thread that this thread is ready.
    thread_ready->signal();

    while (true) {
        // Wait until an RSP task has been sent
        OSTask* task;
        events_context.sp_task_queue.wait_dequeue(task);

        if (task == nullptr) {
            return;
        }
        if (task == &events_context.last_sp_task) {
            // The queue keeps no order between the threads that queue into it, so a task of the game that restarts may
            // still be in it. It isn't run: nothing is left to hear it. (A recomp's own patch may queue the tasks as another
            // type.)
            []<typename T>(moodycamel::BlockingConcurrentQueue<T>& queue) {
                T task_left;
                while (queue.try_dequeue(task_left)) {
                }
            }(events_context.sp_task_queue);
            events_context.sp_tasks_done.signal();
            continue;
        }

        if (!ultramodern::rsp::run_task(PASS_RDRAM task)) {
            fprintf(stderr, "Failed to execute task type: %" PRIu32 "\n", task->t.type);
            ULTRAMODERN_QUICK_EXIT();
        }

        // Tell the game that the RSP has completed
        sp_complete();
    }
}

std::atomic_uint32_t display_refresh_rate = 60;
std::atomic<float> resolution_scale = 1.0f;

uint32_t ultramodern::get_target_framerate(uint32_t original) {
    auto& config = ultramodern::renderer::get_graphics_config();

    switch (config.rr_option) {
        case ultramodern::renderer::RefreshRate::Original:
        default:
            return original;
        case ultramodern::renderer::RefreshRate::Manual:
            return config.rr_manual_value;
        case ultramodern::renderer::RefreshRate::Display:
            return display_refresh_rate.load();
    }
}

uint32_t ultramodern::get_display_refresh_rate() {
    return display_refresh_rate.load();
}

float ultramodern::get_resolution_scale() {
    return resolution_scale.load();
}

void ultramodern::trigger_config_action() {
    events_context.action_queue.enqueue(UpdateConfigAction{});
}

// The graphics thread takes it after every action queued before it: the launcher's lists and screen updates, all of
// them the renderer's before the game's. With Emscripten the VI thread sends no VI while the renderer is in it
// (renderer_stalled()), so the game, its audio interrupts included, starts after it, as if it had started then.
void ultramodern::renderer::prepare_for_game() {
    moodycamel::LightweightSemaphore done;
    events_context.action_queue.enqueue(PrepareForGameAction{ &done });
    done.wait();
}

std::atomic<ultramodern::renderer::SetupResult> renderer_setup_result = ultramodern::renderer::SetupResult::Success;
std::atomic<ultramodern::renderer::GraphicsApi> renderer_chosen_api = ultramodern::renderer::GraphicsApi::Auto;

void gfx_thread_func(uint8_t* rdram, moodycamel::LightweightSemaphore* thread_ready, ultramodern::renderer::WindowHandle window_handle) {
    bool enabled_instant_present = false;
    using namespace std::chrono_literals;

    ultramodern::set_native_thread_name("Gfx Thread");
    ultramodern::set_native_thread_priority(ultramodern::ThreadPriority::Normal);

    auto old_config = ultramodern::renderer::get_graphics_config();

    auto renderer_context = ultramodern::renderer::create_render_context(rdram, window_handle, ultramodern::renderer::get_graphics_config().developer_mode);

    renderer_chosen_api.store(renderer_context->get_chosen_api());
    if (!renderer_context->valid()) {
        renderer_setup_result.store(renderer_context->get_setup_result());
        // Notify the caller thread that this thread is ready.
        thread_ready->signal();
        return;
    }

    if (events_callbacks.gfx_init_callback != nullptr) {
        events_callbacks.gfx_init_callback();
    }

    ultramodern::rsp::init();

    // Notify the caller thread that this thread is ready.
    thread_ready->signal();

    while (!exited) {
        // Try to pull an action from the queue
        Action action;
#if ULTRAMODERN_VIS_WAIT_FOR_RENDERER
        renderer_loop_turns++;
#endif
        if (events_context.action_queue.wait_dequeue_timed(action, 1ms)) {
            // Determine the action type and act on it
            if (const auto* task_action = std::get_if<SpTaskAction>(&action)) {
                // Tell the game that the RSP completed instantly. This will allow it to queue other task types, but it won't
                // start another graphics task until the RDP is also complete. Games usually preserve the RSP inputs until the RDP
                // is finished as well, so sending this early shouldn't be an issue in most cases.
                // If this causes issues then the logic can be replaced with responding to yield requests.
                sp_complete();
                ultramodern::measure_input_latency();

                PTR(u64) displaylist = task_action->task.t.data_ptr;
                ultramodern::extensions::on_displaylist_submitted(displaylist);

                [[maybe_unused]] auto renderer_start = std::chrono::high_resolution_clock::now();
                renderer_context->send_dl(&task_action->task);
                [[maybe_unused]] auto renderer_end = std::chrono::high_resolution_clock::now();

                dp_complete();
                // TODO hook the parsed event up to the actual parsing point when a callback is added to RT64.
                ultramodern::extensions::on_displaylist_parsed(displaylist);
                ultramodern::extensions::on_displaylist_completed(displaylist);
                // printf("Renderer ProcessDList time: %d us\n", static_cast<u32>(std::chrono::duration_cast<std::chrono::microseconds>(renderer_end - renderer_start).count()));
                ultramodern::game_state::graphics_task_over();
            }
            else if (const auto* screen_update_action = std::get_if<ScreenUpdateAction>(&action)) {
                events_context.vi.update_screen_regs = screen_update_action->regs;
                renderer_context->update_screen();
                display_refresh_rate = renderer_context->get_display_framerate();
                resolution_scale = renderer_context->get_resolution_scale();
            }
            else if (const auto* config_action = std::get_if<UpdateConfigAction>(&action)) {
                (void)config_action;
                auto new_config = ultramodern::renderer::get_graphics_config();
                if (renderer_context->update_config(old_config, new_config)) {
                    old_config = new_config;
                }
            }
            else if (const auto* dummy_workload_action = std::get_if<DummyWorkloadAction>(&action)) {
                renderer_context->send_dummy_workload(dummy_workload_action->fb_address);
            }
            else if (const auto* prepare_action = std::get_if<PrepareForGameAction>(&action)) {
                if (prepare_action->put_back_shown != nullptr) {
                    prepare_action->done->signal();
                    rdram_is_back.wait();
                    renderer_context->rdram_put_back(*prepare_action->put_back_shown);
                    continue;
                }
                renderer_context->prepare_for_game();
                prepare_action->done->signal();
            }
        }
    }

    graphics_shutdown_ready.wait();
    renderer_context->shutdown();
}

#define VI_CTRL_TYPE_16             0x00002
#define VI_CTRL_TYPE_32             0x00003
#define VI_CTRL_GAMMA_DITHER_ON     0x00004
#define VI_CTRL_GAMMA_ON            0x00008
#define VI_CTRL_DIVOT_ON            0x00010
#define VI_CTRL_SERRATE_ON          0x00040
#define VI_CTRL_ANTIALIAS_MASK      0x00300
#define VI_CTRL_ANTIALIAS_MODE_1    0x00100
#define VI_CTRL_ANTIALIAS_MODE_2    0x00200
#define VI_CTRL_ANTIALIAS_MODE_3    0x00300
#define VI_CTRL_PIXEL_ADV_MASK      0x01000
#define VI_CTRL_PIXEL_ADV_1         0x01000
#define VI_CTRL_PIXEL_ADV_2         0x02000
#define VI_CTRL_PIXEL_ADV_3         0x03000
#define VI_CTRL_DITHER_FILTER_ON    0x10000

static const OSViMode dummy_mode = []() {
    OSViMode ret{};

    ret.type = 2;
    ret.comRegs.ctrl = VI_CTRL_TYPE_16 | VI_CTRL_GAMMA_DITHER_ON | VI_CTRL_GAMMA_ON | VI_CTRL_DIVOT_ON | VI_CTRL_ANTIALIAS_MODE_1 | VI_CTRL_PIXEL_ADV_3;
    ret.comRegs.width = 0x140;
    ret.comRegs.burst = 0x03E52239;
    ret.comRegs.vSync = 0x20D;
    ret.comRegs.hSync = 0xC15;
    ret.comRegs.leap = 0x0C150C15;
    ret.comRegs.hStart = 0x006C02EC;
    ret.comRegs.xScale = 0x200;
    ret.comRegs.vCurrent = 0x0;

    for (int field = 0; field < 2; field++) {
        ret.fldRegs[field].origin = 0x280;
        ret.fldRegs[field].yScale = 0x400;
        ret.fldRegs[field].vStart = 0x2501FF;
        ret.fldRegs[field].vBurst = 0xE0204;
        ret.fldRegs[field].vIntr = 0x2;
    }

    return ret;
}();

void set_dummy_vi(bool odd) {
    ViState* next_state = events_context.vi.get_next_state();
    next_state->mode = &dummy_mode;
    next_state->control = next_state->mode->comRegs.ctrl;
    // Set up a dummy framebuffer.
    next_state->framebuffer = 0x80700000;
    if (odd) {
        next_state->framebuffer += 0x25800;
    }
}

bool ultramodern::reset_events() {
    // The game's last RSP task and display lists, which read its RDRAM. The renderer is readied for the game's start after
    // them, as for its first (renderer::prepare_for_game, whose wait doesn't end if the program quits).
    events_context.action_queue.enqueue(PrepareForGameAction{ &events_context.lists_done });
    events_context.sp_task_queue.enqueue({ &events_context.last_sp_task });
    for (moodycamel::LightweightSemaphore* done : { &events_context.lists_done, &events_context.sp_tasks_done }) {
        while (!done->wait(10000)) {
            if (exited) {
                return false;
            }
        }
    }
    game_state::forget_tasks();

    std::lock_guard lock{ events_context.message_mutex };
    events_context.sp.mq = NULLPTR;
    events_context.dp.mq = NULLPTR;
    events_context.ai.mq = NULLPTR;
    events_context.si.mq = NULLPTR;

    // The dummy mode and framebuffer, as the VI thread shows them before a game starts (set_dummy_vi).
    std::lock_guard vi_lock{ events_context.vi.update_mutex };
    for (int i = 0; i < 2; i++) {
        *events_context.vi.get_next_state() = ViState{};
        set_dummy_vi(false);
        events_context.vi.cur_state ^= 1;
    }
    return true;
}

// The tasks left as the messages were last delivered for a copy (settle_for_copy).
static ultramodern::game_state::TasksLeft copy_left{};

void ultramodern::game_state::settle_for_copy(RDRAM_ARG1) {
    while (tasks_left().rsp != 0 && !exited) {
        std::this_thread::yield();
    }
    // Every message sent by now is in RDRAM after this, and every one after it is counted in a copy as still to come. The
    // VI's isn't: the next VI sends another.
    const auto held = hold_tasks(copy_left);
    std::lock_guard lock{ events_context.message_mutex };
    deliver_messages(PASS_RDRAM1);
}

void ultramodern::game_state::settle_for_put_back() {
    for (TasksLeft left = tasks_left(); (left.rsp != 0 || left.graphics != 0) && !exited; left = tasks_left()) {
        std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
}

namespace {
    // The events' part of a copy.
    struct EventsState {
        int cur_state;
        int field;
        ViState states[2];
        ultramodern::renderer::ViRegs regs;
        PTR(OSMesgQueue) mqs[4];
        OSMesg msgs[4];
        int32_t graphics_sp_left;
        int32_t graphics_dp_left;
    };
}

void ultramodern::game_state::copy_out_events(std::vector<uint8_t>& to) {
    std::lock_guard lock{ events_context.message_mutex };
    std::lock_guard vi_lock{ events_context.vi.update_mutex };
    const auto& [sp, dp, ai, si] = std::tie(events_context.sp, events_context.dp, events_context.ai, events_context.si);
    put(to, EventsState{
        events_context.vi.cur_state, events_context.vi.field,
        { events_context.vi.states[0], events_context.vi.states[1] }, events_context.vi.regs,
        { sp.mq, dp.mq, ai.mq, si.mq }, { sp.msg, dp.msg, ai.msg, si.msg },
        copy_left.graphics_sp, copy_left.graphics_dp });
}

void ultramodern::game_state::put_back_events(const uint8_t*& from) {
    EventsState state;
    take(from, state);
    {
        std::lock_guard vi_lock{ events_context.vi.update_mutex };
        events_context.vi.cur_state = state.cur_state;
        events_context.vi.field = state.field;
        events_context.vi.states[0] = state.states[0];
        events_context.vi.states[1] = state.states[1];
        events_context.vi.regs = state.regs;
    }
    {
        std::lock_guard lock{ events_context.message_mutex };
        int i = 0;
        const auto put_queue = [&](auto& event) {
            event.mq = state.mqs[i];
            event.msg = state.msgs[i++];
        };
        put_queue(events_context.sp);
        put_queue(events_context.dp);
        put_queue(events_context.ai);
        put_queue(events_context.si);
        // The messages that came before this are the game's that is left.
        clear_external_messages();
    }
    // The display lists the renderer had in hand at the copy have long been drawn, or never will be: the game only hears
    // that they are done.
    for (int32_t left = 0; left < state.graphics_sp_left; left++) {
        sp_complete();
    }
    for (int32_t left = 0; left < state.graphics_dp_left; left++) {
        dp_complete();
    }
}

void ultramodern::game_state::hold_renderer() {
    {
        std::lock_guard lock{ events_context.vi.update_mutex };
        for (int i = 0; i < 2; i++) {
            put_back_shown[i] = static_cast<uint32_t>(events_context.vi.states[i].framebuffer) & 0x1FFFFFFF;
        }
    }
    events_context.action_queue.enqueue(PrepareForGameAction{ &renderer_held, &put_back_shown });
    while (!renderer_held.wait(1000)) {
        if (exited) {
            // The program is closing: the graphics thread, if it gets to the action yet, isn't to wait.
            rdram_is_back.signal();
            return;
        }
    }
    holding_renderer = true;
}

void ultramodern::game_state::let_renderer_go_on() {
    if (std::exchange(holding_renderer, false)) {
        rdram_is_back.signal();
    }
}

static std::atomic<bool> present_at_swap{ false };

void ultramodern::set_present_at_swap(bool present_at_swap_) {
    present_at_swap.store(present_at_swap_, std::memory_order_relaxed);
}

extern "C" void osViSwapBuffer(RDRAM_ARG PTR(void) frameBufPtr) {
    std::lock_guard lock{ events_context.message_mutex };
    events_context.vi.get_next_state()->framebuffer = frameBufPtr;
#if ULTRAMODERN_SCREEN_UPDATE_AFTER_VI
    // The screen update for the framebuffer swapped in, queued now behind the workloads that drew it, as the VI after
    // would queue it (set_present_at_swap). Before the game starts the VI thread shows its own dummy framebuffers, and
    // before a mode is set update_vi() has nothing to show.
    if (present_at_swap.load(std::memory_order_relaxed) && ultramodern::is_game_started() &&
        (events_context.vi.get_next_state()->mode != nullptr)) {
        events_context.vi.update_vi();
        // Its registers set by name: a port may give the action fields of its own.
        ScreenUpdateAction screen_update{};
        screen_update.regs = events_context.vi.regs;
        events_context.action_queue.enqueue_at_swap(screen_update);
    }
#endif
}

extern "C" void osViSetMode(RDRAM_ARG PTR(OSViMode) mode_) {
    std::lock_guard lock{ events_context.message_mutex };
    OSViMode* mode = TO_PTR(OSViMode, mode_);
    ViState* next_state = events_context.vi.get_next_state();
    next_state->mode = mode;
    next_state->control = next_state->mode->comRegs.ctrl;
}

#define OS_VI_GAMMA_ON          0x0001
#define OS_VI_GAMMA_OFF         0x0002
#define OS_VI_GAMMA_DITHER_ON   0x0004
#define OS_VI_GAMMA_DITHER_OFF  0x0008
#define OS_VI_DIVOT_ON          0x0010
#define OS_VI_DIVOT_OFF         0x0020
#define OS_VI_DITHER_FILTER_ON  0x0040
#define OS_VI_DITHER_FILTER_OFF 0x0080

extern "C" void osViSetSpecialFeatures(uint32_t func) {
    std::lock_guard lock{ events_context.message_mutex };
    ViState* next_state = events_context.vi.get_next_state();
    uint32_t* control_out = &next_state->control;
    if ((func & OS_VI_GAMMA_ON) != 0) {
        *control_out |= VI_CTRL_GAMMA_ON;
    }

    if ((func & OS_VI_GAMMA_OFF) != 0) {
        *control_out &= ~VI_CTRL_GAMMA_ON;
    }

    if ((func & OS_VI_GAMMA_DITHER_ON) != 0) {
        *control_out |= VI_CTRL_GAMMA_DITHER_ON;
    }

    if ((func & OS_VI_GAMMA_DITHER_OFF) != 0) {
        *control_out &= ~VI_CTRL_GAMMA_DITHER_ON;
    }

    if ((func & OS_VI_DIVOT_ON) != 0) {
        *control_out |= VI_CTRL_DIVOT_ON;
    }

    if ((func & OS_VI_DIVOT_OFF) != 0) {
        *control_out &= ~VI_CTRL_DIVOT_ON;
    }

    if ((func & OS_VI_DITHER_FILTER_ON) != 0) {
        *control_out |= VI_CTRL_DITHER_FILTER_ON;
        *control_out &= ~VI_CTRL_ANTIALIAS_MASK;
    }

    if ((func & OS_VI_DITHER_FILTER_OFF) != 0) {
        *control_out &= ~VI_CTRL_DITHER_FILTER_ON;
        *control_out |= next_state->mode->comRegs.ctrl & VI_CTRL_ANTIALIAS_MASK;
    }
}

extern "C" void osViBlack(uint8_t active) {
    std::lock_guard lock{ events_context.message_mutex };
    ViState* next_state = events_context.vi.get_next_state();
    uint32_t* state_out = &next_state->state;
    if (active) {
        *state_out |= VI_STATE_BLACK;
    } else {
        *state_out &= ~VI_STATE_BLACK;
    }
}

extern "C" void osViRepeatLine(uint8_t active) {
    std::lock_guard lock{ events_context.message_mutex };
    ViState* next_state = events_context.vi.get_next_state();
    uint32_t* state_out = &next_state->state;
    if (active) {
        *state_out |= VI_STATE_REPEATLINE;
    } else {
        *state_out &= ~VI_STATE_REPEATLINE;
    }
}

extern "C" void osViSetXScale(float scale) {
    if (scale != 1.0f) {
        assert(false);
    }
}

extern "C" void osViSetYScale(float scale) {
    if (scale != 1.0f) {
        assert(false);
    }
}

extern "C" PTR(void) osViGetNextFramebuffer() {
    return events_context.vi.get_next_state()->framebuffer;
}

extern "C" PTR(void) osViGetCurrentFramebuffer() {
    return events_context.vi.get_cur_state()->framebuffer;
}

void ultramodern::submit_rsp_task(RDRAM_ARG PTR(OSTask) task_) {
    OSTask* task = TO_PTR(OSTask, task_);

    // Send gfx tasks to the graphics action queue
    if (task->t.type == M_GFXTASK) {
        events_context.action_queue.enqueue(SpTaskAction{ *task });
    }
    // Set all other tasks as the RSP task
    else {
        events_context.sp_task_queue.enqueue(task);
    }
}

void ultramodern::send_si_message() {
    ultramodern::enqueue_external_message_src(events_context.si.mq, events_context.si.msg, false, ultramodern::EventMessageSource::Si);
}

void ultramodern::init_events(RDRAM_ARG ultramodern::renderer::WindowHandle window_handle) {
    moodycamel::LightweightSemaphore gfx_thread_ready;
    moodycamel::LightweightSemaphore task_thread_ready;
    events_context.rdram = rdram;
    events_context.sp.gfx_thread = std::thread{ gfx_thread_func, rdram, &gfx_thread_ready, window_handle };
    events_context.sp.task_thread = std::thread{ task_thread_func, rdram, &task_thread_ready };

    // Wait for the two sp threads to be ready before continuing to prevent the game from
    // running before we're able to handle RSP tasks.
    gfx_thread_ready.wait();
    task_thread_ready.wait();

    ultramodern::renderer::SetupResult setup_result = renderer_setup_result.load();
    if (setup_result != ultramodern::renderer::SetupResult::Success) {
        auto show_renderer_error = [](const std::string& msg) {
            std::string error_msg = "An error has been encountered on startup: " + msg;

            ultramodern::error_handling::message_box(error_msg.c_str());
        };

        const std::string driver_os_suffix = "\nPlease make sure your GPU drivers and your OS are up to date.";
        switch (setup_result) {
            case ultramodern::renderer::SetupResult::Success:
                break;
            case ultramodern::renderer::SetupResult::DynamicLibrariesNotFound:
                show_renderer_error("Failed to load dynamic libraries. Make sure the DLLs are next to the recomp executable.");
                break;
            case ultramodern::renderer::SetupResult::InvalidGraphicsAPI:
                show_renderer_error(ultramodern::renderer::get_graphics_api_name(renderer_chosen_api.load()) + " is not supported on this platform. Please select a different graphics API.");
                break;
            case ultramodern::renderer::SetupResult::GraphicsAPINotFound:
                show_renderer_error("Unable to initialize " + ultramodern::renderer::get_graphics_api_name(renderer_chosen_api.load()) + "." + driver_os_suffix);
                break;
            case ultramodern::renderer::SetupResult::GraphicsDeviceNotFound:
                show_renderer_error("Unable to find compatible graphics device." + driver_os_suffix);
                break;
        }
        throw std::runtime_error("Failed to initialize the renderer");
    }

    events_context.vi.thread = std::thread{ vi_thread_func };
}

void ultramodern::join_event_threads() {
    events_context.sp.gfx_thread.join();
    events_context.vi.thread.join();

    // Send a null RSP task to indicate that the RSP task thread should exit.
    events_context.sp_task_queue.enqueue(nullptr);
    events_context.sp.task_thread.join();
}
