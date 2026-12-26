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

// What a copy of the game must hold of RDRAM: the game's, the patches', the mods' and the heap's. One part from
// 0x80000000, unless the runtime keeps more games at once, each its own. The last can grow as the game runs, by bytes
// that were 0 until then. To put a copy back, first its state (put_back), then the parts as they are listed after that.
struct Part {
    uint8_t* at;
    size_t size;
    bool still;  // nothing has written it since the last copy_out or put_back
};
void rdram_parts(RDRAM_ARG std::vector<Part>& parts);

void copy_out(std::vector<uint8_t>& to);
size_t put_back(RDRAM_ARG const uint8_t* from);

} // namespace recomp::game_state

#endif
