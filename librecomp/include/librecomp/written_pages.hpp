#ifndef __LIBRECOMP_WRITTEN_PAGES_HPP__
#define __LIBRECOMP_WRITTEN_PAGES_HPP__

// recomp.cpp's side of game_state.hpp's written_pages.

#include <cstddef>
#include <cstdint>

namespace recomp::written_pages {

// Whether track_writes was called: Windows must be told as RDRAM is reserved.
bool tracked();
void set_memory(uint8_t* rdram, size_t size);

} // namespace recomp::written_pages

#endif
