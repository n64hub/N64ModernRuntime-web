#ifndef __ultramodern_HPP__
#define __ultramodern_HPP__

#include <thread>
#include <atomic>
#include "ultramodern/displaylists.hpp"
#include <cassert>
#include <stdexcept>
#include <span>
#include <chrono>
#include <filesystem>

#undef MOODYCAMEL_DELETE_FUNCTION
#define MOODYCAMEL_DELETE_FUNCTION = delete
#include "lightweightsemaphore.h"

#include "ultra64.h"

#include "ultramodern/error_handling.hpp"
#include "ultramodern/events.hpp"
#include "ultramodern/input.hpp"
#include "ultramodern/renderer_context.hpp"
#include "ultramodern/rsp.hpp"
#include "ultramodern/threads.hpp"

struct UltraThreadContext {
    std::thread host_thread;
    // What the thread waits on for its turn to run. A game's restart (src/restart.cpp) ends the thread through it: it
    // knows every one there is, from osCreateThread until its host thread has ended and its context is deleted.
    struct Turn : moodycamel::LightweightSemaphore {
        Turn();
        ~Turn();
        // Throws thread_terminated if the game restarts, before anything of its RDRAM is read, which is about to be
        // written over.
        void wait();
        // Set by a restart (end_game_threads): the thread ends wherever it waits, and runs no other as it does.
        std::atomic_bool ended = false;
    } running;
    moodycamel::LightweightSemaphore initialized;
};

namespace ultramodern {

constexpr uint32_t save_size = 1024 * 1024 / 8; // Maximum save size, 1Mbit for flash

// Initialization.
void preinit(RDRAM_ARG renderer::WindowHandle window_handle);
void init_saving(RDRAM_ARG1);
void init_events(RDRAM_ARG renderer::WindowHandle window_handle);
void init_timers(RDRAM_ARG1);
void init_thread_cleanup();

// Saving
void change_save_file(const std::u8string& subfolder, const std::u8string& name);
std::filesystem::path get_save_file_path();

// Thread queues.
constexpr PTR(PTR(OSThread)) running_queue = (PTR(PTR(OSThread)))-1;

void thread_queue_insert(RDRAM_ARG PTR(PTR(OSThread)) queue, PTR(OSThread) toadd);
PTR(OSThread) thread_queue_pop(RDRAM_ARG PTR(PTR(OSThread)) queue);
bool thread_queue_remove(RDRAM_ARG PTR(PTR(OSThread)) queue_, PTR(OSThread) t_);
bool thread_queue_empty(RDRAM_ARG PTR(PTR(OSThread)) queue);
PTR(OSThread) thread_queue_peek(RDRAM_ARG PTR(PTR(OSThread)) queue);

// Message queues.
enum class EventMessageSource : int {
    Timer,
    Sp,
    Si,
    Ai,
    Vi,
    Pi,
    Dp,
};

struct MessageQueueControl {
    bool requeue_timer = true;
    bool requeue_sp = true;
    bool requeue_si = true;
    bool requeue_ai = false;
    bool requeue_vi = false;
    bool requeue_pi = false;
    bool requeue_dp = true;
};
void set_message_queue_control(const MessageQueueControl& mqc);
void enqueue_external_message_src(PTR(OSMesgQueue) mq, OSMesg msg, bool jam, EventMessageSource src);
void enqueue_external_message(PTR(OSMesgQueue) mq, OSMesg msg, bool jam, bool requeue_if_blocked);
void wait_for_external_message(RDRAM_ARG1);
void wait_for_external_message_timed(RDRAM_ARG1, u32 millis);

// Thread scheduling.
void check_running_queue(RDRAM_ARG1);
void run_next_thread_and_wait(RDRAM_ARG1);
void resume_thread_and_wait(RDRAM_ARG OSThread* t);
void schedule_running_thread(RDRAM_ARG PTR(OSThread) t);
void cleanup_thread(UltraThreadContext* thread_context);
struct thread_terminated : std::exception {};

enum class ThreadPriority {
    Low,
    Normal,
    High,
    VeryHigh,
    Critical
};

void set_native_thread_name(const std::string& name);
void set_native_thread_priority(ThreadPriority pri);
PTR(OSThread) this_thread();
void set_entrypoint_thread();
bool is_entrypoint_thread();
bool is_game_thread();
void submit_rsp_task(RDRAM_ARG PTR(OSTask) task);
void send_si_message();
uint32_t get_speed_multiplier();

// Time
std::chrono::high_resolution_clock::time_point get_start();
std::chrono::high_resolution_clock::duration time_since_start();
void measure_input_latency();
void sleep_milliseconds(uint32_t millis);
void sleep_until(const std::chrono::high_resolution_clock::time_point& time_point);

// Graphics
uint32_t get_target_framerate(uint32_t original);
uint32_t get_display_refresh_rate();
float get_resolution_scale();
void trigger_config_action();

// Audio
void init_audio();
void set_audio_frequency(uint32_t freq);
void queue_audio_buffer(RDRAM_ARG PTR(s16) audio_data, uint32_t byte_count);
uint32_t get_remaining_audio_bytes();

struct audio_callbacks_t {
    using queue_samples_t = void(int16_t*, size_t);
    using get_samples_remaining_t = size_t();
    using set_frequency_t = void(uint32_t);
    queue_samples_t* queue_samples;
    get_samples_remaining_t* get_frames_remaining;
    set_frequency_t* set_frequency;
};

// TODO: Most of the members of this struct are not used by ultramodern. Should we move them to librecomp instead?
struct gfx_callbacks_t {
    using gfx_data_t = void*;
    using create_gfx_t = gfx_data_t();
    using create_window_t = renderer::WindowHandle(gfx_data_t);
    using update_gfx_t = void(gfx_data_t);

    create_gfx_t* create_gfx;
    create_window_t* create_window;
    update_gfx_t* update_gfx;
};

bool is_game_started();

/**
 * Shows a framebuffer from the moment the game swaps it in (osViSwapBuffer), not from the VI after: the screen update
 * for it is queued at the swap, and the VI after it queues none for the same registers. The renderer then presents a
 * frame a VI sooner (16.7 ms at NTSC's 60). Only with ULTRAMODERN_SCREEN_UPDATE_AFTER_VI; off unless set. Any thread.
 */
void set_present_at_swap(bool present_at_swap);

void quit();
void join_event_threads();
void join_thread_cleaner_thread();
void join_saving_thread();

void set_audio_callbacks(const audio_callbacks_t& callbacks);

/**
 * Register all the callbacks used by `ultramodern`, most of them being optional.
 *
 * The following arguments contain mandatory callbacks that need to be registered (i.e., can't be `nullptr`):
 * - `rsp_callbacks`
 * - `renderer_callbacks`
 *
 * It must be called only once and it must be called before `ultramodern::preinit`.
 */
void set_callbacks(
    const rsp::callbacks_t& rsp_callbacks,
    const renderer::callbacks_t& renderer_callbacks,
    const audio_callbacks_t& audio_callbacks,
    const input::callbacks_t& input_callbacks,
    const gfx_callbacks_t& gfx_callbacks,
    const events::callbacks_t& events_callbacks,
    const error_handling::callbacks_t& error_handling_callbacks,
    const threads::callbacks_t& threads_callbacks
);
} // namespace ultramodern

namespace ultramodern {
// Every VI from the next one on comes this much later (earlier, if negative) than it would have: the VI clock, and so
// the game's frames, move by it. Any thread. For a game kept in step with other copies of itself (netplay), whose copy
// ahead of the others slows by a little each frame. ULTRAMODERN_DELAY_VIS says a runtime has it.
void delay_vis(std::chrono::microseconds by);
// The VI thread's, at the end of each VI: total_vis for the VI it counted (counted), on the clock delay_vis() moved.
uint64_t vi_delay_count(uint64_t counted);
} // namespace ultramodern
#define ULTRAMODERN_DELAY_VIS 1

namespace ultramodern {
// A game's restart (recomp::restart_game), in the order it calls them.
// Ends every game thread, called on the one that runs: the others wait to be resumed, and end from there. The caller
// ends as it throws thread_terminated, which it must do next.
void end_game_threads();
// Waits, on another thread, until all of them have ended. False if the program quits meanwhile.
bool wait_for_game_threads_ended();
// Puts what the runtime holds for the game back as it was before the game started, after its last thread has ended: its
// timers, its events' message queues, the messages on their way, its VI mode, osSetTime's clock. The RSP tasks and display
// lists it had queued are done first, since they read its RDRAM. False if the program quits meanwhile.
bool reset_game_state();
// Makes the calling thread, which runs the entrypoint again, one of the game's (is_game_thread).
void set_restart_thread();

// Its parts, each in the file that holds what it resets.
void clear_timers();
bool reset_events();
void clear_external_messages();
void clear_running_queue();
} // namespace ultramodern

#define MIN(a, b) ((a) < (b) ? (a) : (b))

#define debug_printf(...)
//#define debug_printf(...) printf(__VA_ARGS__);

#endif
