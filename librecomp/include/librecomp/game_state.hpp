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

// Before recomp::start, for a recomp that will ask written_pages. Costs nothing until it does.
void track_writes();
// The 4 KB pages of a part that may have been written since this was last asked for them (or since the start), by their
// number in it, and counts anew. A page is counted anew before it is told, so a caller that reads them after this misses
// nothing. False where the system can't tell, or `at` is no memory of RDRAM's own: then any page may have been.
bool written_pages(const uint8_t* at, size_t size, std::vector<uint32_t>& pages);

void copy_out(std::vector<uint8_t>& to);
size_t put_back(RDRAM_ARG const uint8_t* from);

} // namespace recomp::game_state

#endif
