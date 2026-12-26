#ifndef __LIBRECOMP_GAME_STATE_HPP__
#define __LIBRECOMP_GAME_STATE_HPP__

// ultramodern::game_state with what librecomp holds of the game: the overlays it has loaded, and its save, which put_back
// has written to its file again if it differs.

#include <cstddef>
#include <cstdint>
#include <vector>

#include "ultramodern/game_state.hpp"

namespace recomp::game_state {

using ultramodern::game_state::possible;
using ultramodern::game_state::settle_for_copy;
using ultramodern::game_state::settle_for_put_back;

// How much of RDRAM a copy of the game must hold, from 0x80000000: the game's, the patches', the mods' and the heap's. It
// can grow as the game runs, by bytes that were 0 until then.
size_t rdram_size();

void copy_out(std::vector<uint8_t>& to);
size_t put_back(const uint8_t* from);

} // namespace recomp::game_state

#endif
