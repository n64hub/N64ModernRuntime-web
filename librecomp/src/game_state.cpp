#include "librecomp/game_state.hpp"

#include "librecomp/addresses.hpp"
#include "librecomp/overlays.hpp"

// ultramodern's save.cpp's
void copy_out_save(std::vector<uint8_t>& to);
size_t put_back_save(const uint8_t* from);

void recomp::game_state::rdram_parts(RDRAM_ARG std::vector<Part>& parts) {
    // The heap is the last thing in it.
    parts.assign({ { rdram, recomp::heap_end() - 0x80000000U, false } });
}

void recomp::game_state::copy_out(std::vector<uint8_t>& to) {
    recomp::overlays::copy_out_loaded_overlays(to);
    copy_out_save(to);
    ultramodern::game_state::copy_out(to);
}

size_t recomp::game_state::put_back(RDRAM_ARG const uint8_t* from) {
    const uint8_t* at = from;
    at += recomp::overlays::put_back_loaded_overlays(at);
    at += put_back_save(at);
    at += ultramodern::game_state::put_back(at);
    return at - from;
}
