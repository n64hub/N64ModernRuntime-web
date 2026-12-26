#include "librecomp/game_state.hpp"

// recomp::game_state::written_pages: which of RDRAM's pages were written, as the system keeps count of it. Comparing all
// of RDRAM with a copy to find out reads some 32 MB, which holds the game up for milliseconds each time.

#include "librecomp/written_pages.hpp"

#if defined(_WIN32)
#   include <Windows.h>
#elif defined(__linux__)
#   include <cerrno>
#   include <fcntl.h>
#   include <linux/userfaultfd.h>
#   include <sys/ioctl.h>
#   include <sys/syscall.h>
#   include <unistd.h>
#endif

static constexpr size_t page_size = 4096;
static bool tracked = false;
static uint8_t* memory = nullptr;
static size_t memory_size = 0;

void recomp::game_state::track_writes() {
    tracked = true;
}

uint8_t* recomp::written_pages::set_memory(uint8_t* rdram, size_t size, [[maybe_unused]] size_t reserved) {
#if defined(_WIN32)
    if (tracked) {
        void* const watched = VirtualAlloc(nullptr, reserved, MEM_RESERVE | MEM_WRITE_WATCH, PAGE_NOACCESS);
        if (watched != nullptr && VirtualAlloc(watched, size, MEM_COMMIT, PAGE_READWRITE) != nullptr) {
            VirtualFree(rdram, 0, MEM_RELEASE);
            rdram = static_cast<uint8_t*>(watched);
        }
        else if (watched != nullptr) {
            VirtualFree(watched, 0, MEM_RELEASE);
        }
    }
#endif
    memory = rdram;
    memory_size = size;
    return rdram;
}

#if defined(_WIN32)

static bool ask(const uint8_t* at, size_t size, std::vector<uint32_t>& pages) {
    static std::vector<void*> found;
    found.resize(size / page_size);
    ULONG_PTR count = found.size();
    DWORD granularity;
    // Fails where RDRAM wasn't reserved with MEM_WRITE_WATCH.
    if (GetWriteWatch(WRITE_WATCH_FLAG_RESET, const_cast<uint8_t*>(at), size, found.data(), &count, &granularity) != 0) {
        return false;
    }
    for (ULONG_PTR i = 0; i < count; i++) {
        pages.push_back(static_cast<uint32_t>((static_cast<uint8_t*>(found[i]) - at) / page_size));
    }
    return true;
}

#elif defined(__linux__)

// Linux 6.7's PAGEMAP_SCAN on memory whose pages a userfaultfd protects, the first write to each taking the protection
// off in the kernel (UFFD_FEATURE_WP_ASYNC). As linux/fs.h and linux/userfaultfd.h have them, for a build on older ones.
namespace {
    struct ScanArg {
        uint64_t size, flags, start, end, walk_end, vec, vec_len, max_pages;
        uint64_t category_inverted, category_mask, category_anyof_mask, return_mask;
    };
    struct Region {
        uint64_t start, end, categories;
    };
    constexpr unsigned long pagemap_scan = _IOWR('f', 16, ScanArg);
    constexpr uint64_t protect_found = 1 << 0, only_where_async = 1 << 1;
    constexpr uint64_t page_written = 1 << 1;
    constexpr uint64_t feature_wp_unpopulated = 1 << 13, feature_wp_async = 1 << 15;
    constexpr int user_mode_only = 1;

    // The file the scan is asked of, or -1 where the kernel has none of this or a sandbox refuses it.
    int open_scan() {
        if (sysconf(_SC_PAGESIZE) != static_cast<long>(page_size)) {
            return -1;
        }
        const int fault = static_cast<int>(syscall(SYS_userfaultfd, O_CLOEXEC | O_NONBLOCK | user_mode_only));
        if (fault < 0) {
            return -1;
        }
        uffdio_api api{};
        api.api = UFFD_API;
        api.features = feature_wp_unpopulated | feature_wp_async;
        uffdio_register all{};
        all.range = { reinterpret_cast<uint64_t>(memory), memory_size };
        all.mode = UFFDIO_REGISTER_MODE_WP;
        if (ioctl(fault, UFFDIO_API, &api) != 0 || ioctl(fault, UFFDIO_REGISTER, &all) != 0) {
            close(fault);
            return -1;
        }
        // The protection lasts as long as `fault` is open: until the program ends.
        const int scan = open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC);
        if (scan < 0) {
            close(fault);
        }
        return scan;
    }
}

static bool ask(const uint8_t* at, size_t size, std::vector<uint32_t>& pages) {
    static const int scan = open_scan();
    if (scan < 0) {
        return false;
    }
    const uint64_t start = reinterpret_cast<uint64_t>(at);
    Region found[256];
    ScanArg arg{};
    arg.size = sizeof(arg);
    arg.flags = protect_found | only_where_async;
    arg.start = start;
    arg.end = start + size;
    arg.vec = reinterpret_cast<uint64_t>(found);
    arg.vec_len = std::size(found);
    arg.category_mask = page_written;
    arg.return_mask = page_written;
    while (arg.start < arg.end) {
        const int count = ioctl(scan, pagemap_scan, &arg);
        if (count < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        for (int i = 0; i < count; i++) {
            for (uint64_t page = found[i].start; page < found[i].end; page += page_size) {
                pages.push_back(static_cast<uint32_t>((page - start) / page_size));
            }
        }
        arg.start = arg.walk_end;
    }
    return true;
}

#else

static bool ask(const uint8_t*, size_t, std::vector<uint32_t>&) {
    return false;
}

#endif

bool recomp::game_state::written_pages(const uint8_t* at, size_t size, std::vector<uint32_t>& pages) {
    pages.clear();
    size = (size + page_size - 1) / page_size * page_size;
    if (!tracked || at < memory || at + size > memory + memory_size) {
        return false;
    }
    return ask(at, size, pages);
}
