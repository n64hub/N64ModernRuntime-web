#ifndef __ULTRAMODERN_GAME_STATE_HPP__
#define __ULTRAMODERN_GAME_STATE_HPP__

// What the runtime holds of a running game outside its RDRAM, copied out and put back, for a recomp that takes the game
// back to where it was: its threads and their stacks (coroutines.hpp, which must be on), the thread that is next to run,
// the messages not delivered yet, the video interface, the events' queues, the RSP and RDP tasks still to be told done,
// and the clock, which goes on from the copy's time. A recomp uses recomp::game_state (librecomp/game_state.hpp), which
// adds librecomp's own; RDRAM is the caller's.
//
// A game with a timer running (osSetTimer) isn't supported: possible() is false once it has set one.

#include <cstddef>
#include <cstdint>
#include <vector>

#include "ultramodern/ultra64.h"

namespace ultramodern::game_state {

// Any thread.
bool possible();

// All of these on the thread the game's threads run on. Before the coroutines::aside() that copies: waits for the RSP
// task in hand (a fraction of a ms), as it writes RDRAM, and delivers the messages that have come.
void settle_for_copy(RDRAM_ARG1);
// Before the one that puts a copy back: waits until the renderer has read every display list queued.
void settle_for_put_back();

// From aside's function.
void copy_out(std::vector<uint8_t>& to);
// Returns how much of it was read. RDRAM is still to be put back, before aside's function returns: the renderer waits
// until then, and is told (renderer::RendererContext::rdram_put_back).
size_t put_back(const uint8_t* from);

} // namespace ultramodern::game_state

#endif
