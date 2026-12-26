#ifndef __LIBRECOMP_WRITTEN_PAGES_HPP__
#define __LIBRECOMP_WRITTEN_PAGES_HPP__

// recomp.cpp's side of game_state.hpp's written_pages.

#include <cstddef>
#include <cstdint>

namespace recomp::written_pages {

// RDRAM as recomp.cpp has just reserved it (`reserved` bytes, the first `size` of them committed), and as the game is to
// use it: where track_writes was called, Windows must be told as memory is reserved, so another takes its place.
uint8_t* set_memory(uint8_t* rdram, size_t size, size_t reserved);

} // namespace recomp::written_pages

#endif
