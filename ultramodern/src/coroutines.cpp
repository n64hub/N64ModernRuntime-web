#include "ultramodern/coroutines.hpp"

#include "game_state_parts.hpp"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#if defined(__x86_64__) && (defined(__clang__) || defined(__GNUC__)) && (defined(_WIN32) || defined(__linux__))
#define COROUTINES_SUPPORTED 1
#endif

#if COROUTINES_SUPPORTED
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#else
#include <sys/mman.h>
#endif

// Saves this stack's place in *from and goes on where `to` was saved. On the stack go the registers a called function
// keeps, the SSE control word and the x87 one, and on Windows the bounds of the stack, which the system looks an exception's
// handler up within and big frames are checked against.
extern "C" void ultramodern_coroutine_switch(void** from, void* to);

#ifdef _WIN32
// clang-cl reads assembly as Intel's unless told, and goes on with what a file's leaves set.
#ifdef _MSC_VER
#define ASM_BEFORE ".att_syntax prefix\n"
#define ASM_AFTER ".intel_syntax noprefix\n"
#else
#define ASM_BEFORE
#define ASM_AFTER
#endif
__asm__(ASM_BEFORE R"(
    .text
    .globl ultramodern_coroutine_switch
    .p2align 4
ultramodern_coroutine_switch:
    pushq %rbp
    pushq %rbx
    pushq %rdi
    pushq %rsi
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    pushq %gs:0x1478
    pushq %gs:0x10
    pushq %gs:0x08
    subq $176, %rsp
    movups %xmm6, (%rsp)
    movups %xmm7, 16(%rsp)
    movups %xmm8, 32(%rsp)
    movups %xmm9, 48(%rsp)
    movups %xmm10, 64(%rsp)
    movups %xmm11, 80(%rsp)
    movups %xmm12, 96(%rsp)
    movups %xmm13, 112(%rsp)
    movups %xmm14, 128(%rsp)
    movups %xmm15, 144(%rsp)
    stmxcsr 160(%rsp)
    fnstcw 164(%rsp)
    movq %rsp, (%rcx)
    movq %rdx, %rsp
    movups (%rsp), %xmm6
    movups 16(%rsp), %xmm7
    movups 32(%rsp), %xmm8
    movups 48(%rsp), %xmm9
    movups 64(%rsp), %xmm10
    movups 80(%rsp), %xmm11
    movups 96(%rsp), %xmm12
    movups 112(%rsp), %xmm13
    movups 128(%rsp), %xmm14
    movups 144(%rsp), %xmm15
    ldmxcsr 160(%rsp)
    fldcw 164(%rsp)
    addq $176, %rsp
    popq %gs:0x08
    popq %gs:0x10
    popq %gs:0x1478
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rsi
    popq %rdi
    popq %rbx
    popq %rbp
    retq
)" ASM_AFTER);
// Words, from the saved place up, of a stack as the switch leaves it.
constexpr size_t control_word = 20;
constexpr size_t bounds_word = 22;
constexpr size_t return_word = 33;
constexpr uint32_t x87_control = 0x27F;
#else
__asm__(R"(
    .text
    .globl ultramodern_coroutine_switch
    .type ultramodern_coroutine_switch, @function
    .p2align 4
ultramodern_coroutine_switch:
    pushq %rbp
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    subq $8, %rsp
    stmxcsr (%rsp)
    fnstcw 4(%rsp)
    movq %rsp, (%rdi)
    movq %rsi, %rsp
    ldmxcsr (%rsp)
    fldcw 4(%rsp)
    addq $8, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    popq %rbp
    retq
    .size ultramodern_coroutine_switch, .-ultramodern_coroutine_switch
)");
constexpr size_t control_word = 0;
constexpr size_t return_word = 7;
constexpr uint32_t x87_control = 0x37F;
#endif

namespace {

using namespace ultramodern::coroutines;

constexpr size_t page = 4096;
// aside()'s own stack.
constexpr int beside = most;
constexpr int stacks_count = most + 1;

// Plain data, copied whole: with the used bytes of each stack in use, all there is to the coroutines.
struct Coroutine {
    bool used;
    void* at;  // where it waits: its stack's saved place
    void (*entry)(void*);
    void* arg;
};
struct Table {
    Coroutine each[most];
    int running;
} table = { {}, host };

uint8_t* stacks = nullptr;
bool has_memory[stacks_count] = {};

// The host thread's own stack, and aside's: neither is in a copy.
void* host_at = nullptr;
void* beside_at = nullptr;
struct {
    void (*f)(void*);
    void* arg;
} asked;

[[noreturn]] void fail(const char* what) {
    std::fprintf(stderr, "ultramodern: %s\n", what);
    std::fflush(stderr);
    std::abort();
}

uint8_t* stack_top(int which) {
    return stacks + (size_t(which) + 1) * stack_size;
}

// Memory for a stack the first time one is made there; it keeps it. The lowest page has none, so a stack that runs over
// stops the program there and not in the stack below.
void give_memory(int which) {
    if (stacks == nullptr) {
#ifdef _WIN32
        stacks = static_cast<uint8_t*>(VirtualAlloc(nullptr, stacks_count * stack_size, MEM_RESERVE, PAGE_NOACCESS));
#else
        void* all = mmap(nullptr, stacks_count * stack_size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        stacks = all == MAP_FAILED ? nullptr : static_cast<uint8_t*>(all);
#endif
        if (stacks == nullptr) {
            fail("no address space for the game's threads");
        }
    }
    if (!has_memory[which]) {
        uint8_t* from = stacks + size_t(which) * stack_size + page;
#ifdef _WIN32
        has_memory[which] = VirtualAlloc(from, stack_size - page, MEM_COMMIT, PAGE_READWRITE) != nullptr;
#else
        has_memory[which] = mprotect(from, stack_size - page, PROT_READ | PROT_WRITE) == 0;
#endif
        if (!has_memory[which]) {
            fail("no memory for a game thread's stack");
        }
    }
}

// A stack to switch to that calls entry, which must not return.
void* new_stack(int which, void (*entry)()) {
    give_memory(which);
    // Over the address the switch returns to: where entry's own return address would be, 0, at which a walk of the stack
    // ends, and on Windows the room a function may use above it. Nine words in all, as a function starts 8 bytes off a
    // multiple of 16.
    uint64_t* at = reinterpret_cast<uint64_t*>(stack_top(which)) - 9 - 1 - return_word;
    std::memset(at, 0, (return_word + 10) * sizeof(uint64_t));
    at[control_word] = 0x1F80 | uint64_t(x87_control) << 32;
    at[return_word] = reinterpret_cast<uint64_t>(entry);
#ifdef _WIN32
    uint8_t* lowest = stack_top(which) - stack_size;
    at[bounds_word] = reinterpret_cast<uint64_t>(stack_top(which));
    at[bounds_word + 1] = reinterpret_cast<uint64_t>(lowest + page);
    at[bounds_word + 2] = reinterpret_cast<uint64_t>(lowest);
#endif
    return at;
}

void run_entry() {
    const Coroutine& self = table.each[table.running];
#ifdef _WIN32
    // What an exception nothing caught reaches on a thread of the system's: a program's own report of a crash
    // (SetUnhandledExceptionFilter) is called from there, and there is no such frame under this one.
    __try {
        self.entry(self.arg);
    } __except (UnhandledExceptionFilter(GetExceptionInformation())) {
        TerminateProcess(GetCurrentProcess(), GetExceptionCode());
    }
#else
    self.entry(self.arg);
#endif
    fail("a game thread's coroutine returned");
}

void run_beside() {
    while (true) {
        asked.f(asked.arg);
        ultramodern::game_state::let_renderer_go_on();
        ultramodern_coroutine_switch(&beside_at, table.running == host ? host_at : table.each[table.running].at);
    }
}

void go(void** from, int to) {
    if (to != host && !table.each[to].used) {
        fail("a switch to a game thread that has ended");
    }
    table.running = to;
    ultramodern_coroutine_switch(from, to == host ? host_at : table.each[to].at);
}

void** place(int which) {
    return which == host ? &host_at : &table.each[which].at;
}

} // namespace

bool ultramodern::coroutines::supported() {
    return true;
}

int ultramodern::coroutines::make(void (*entry)(void*), void* arg) {
    for (int i = 0; i < most; i++) {
        if (!table.each[i].used) {
            table.each[i] = { true, new_stack(i, run_entry), entry, arg };
            return i;
        }
    }
    fail("too many game threads");
}

int ultramodern::coroutines::current() {
    return table.running;
}

void ultramodern::coroutines::switch_to(int to) {
    if (to != table.running) {
        go(place(table.running), to);
    }
}

void ultramodern::coroutines::end(int to) {
    table.each[table.running].used = false;
    void* never;
    go(&never, to);
    fail("a game thread that has ended ran on");
}

void ultramodern::coroutines::forget(int which) {
    table.each[which].used = false;
}

void ultramodern::coroutines::aside(void (*f)(void*), void* arg) {
    if (beside_at == nullptr) {
        beside_at = new_stack(beside, run_beside);
    }
    asked = { f, arg };
    ultramodern_coroutine_switch(place(table.running), beside_at);
}

void ultramodern::coroutines::copy_out(std::vector<uint8_t>& to) {
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(&table);
    to.assign(bytes, bytes + sizeof(table));
    for (int i = 0; i < most; i++) {
        if (table.each[i].used) {
            to.insert(to.end(), static_cast<uint8_t*>(table.each[i].at), stack_top(i));
        }
    }
}

void ultramodern::coroutines::put_back(const uint8_t* from, size_t size) {
    std::memcpy(&table, from, sizeof(table));
    size_t at = sizeof(table);
    for (int i = 0; i < most; i++) {
        if (table.each[i].used) {
            const size_t used = stack_top(i) - static_cast<uint8_t*>(table.each[i].at);
            std::memcpy(table.each[i].at, from + at, used);
            at += used;
        }
    }
    if (at != size) {
        fail("a copy of the game's threads isn't whole");
    }
}

#else

bool ultramodern::coroutines::supported() {
    return false;
}

int ultramodern::coroutines::make(void (*)(void*), void*) { std::abort(); }
int ultramodern::coroutines::current() { return host; }
void ultramodern::coroutines::switch_to(int) { std::abort(); }
void ultramodern::coroutines::end(int) { std::abort(); }
void ultramodern::coroutines::forget(int) {}
void ultramodern::coroutines::aside(void (*)(void*), void*) { std::abort(); }
void ultramodern::coroutines::copy_out(std::vector<uint8_t>&) { std::abort(); }
void ultramodern::coroutines::put_back(const uint8_t*, size_t) { std::abort(); }

#endif

static std::atomic_bool requested = false;
static std::atomic_bool on = false;

void ultramodern::coroutines::request(bool wanted) {
    requested = wanted;
}

bool ultramodern::coroutines::enabled() {
    return on.load(std::memory_order_relaxed);
}

void ultramodern::coroutines::begin_game() {
    on = supported() && requested;
}
