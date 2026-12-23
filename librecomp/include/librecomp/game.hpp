#ifndef __RECOMP_GAME__
#define __RECOMP_GAME__

#include <vector>
#include <filesystem>
#include <functional>

#include "recomp.h"
#include "rsp.hpp"
#include <ultramodern/ultramodern.hpp>

namespace recomp {
    enum class SaveType {
        None,
        Eep4k,
        Eep16k,
        Sram,
        Flashram,
        AllowAll, // Allows all save types to work and reports eeprom size as 16kbit.
    };

    struct GameEntry {
        uint64_t rom_hash;
        std::string internal_name;
        std::string display_name;
        std::u8string game_id;
        std::string mod_game_id;
        SaveType save_type = SaveType::None;
        std::span<const char> thumbnail_bytes;
        bool is_enabled;
        // Only needed for mod function hooking support, not needed if `has_compressed_code` is false.
        std::vector<uint8_t> (*decompression_routine)(std::span<const uint8_t> compressed_rom) = nullptr;
        bool has_compressed_code = false;
        // A bit for each port holding a file-backed Controller Pak (librecomp/src/pak.cpp), bit 0 for controller 1.
        // None by default: a port without its bit answers that no pak is plugged in.
        uint8_t controller_pak_ports = 0;
        // For a game whose own settings choose what a port's slot holds. Called each time the game initializes the pak
        // in a port of controller_pak_ports, it returns the pak's banks, 1 to 62 (libultra's PFS_MAX_BANKS; a pak of
        // another size has its files moved to one of that size, if they fit), or 0 for a Rumble Pak in the slot in
        // place of the Controller Pak, which osPfsInitPak fails with PFS_ERR_DEVICE as libultra's does. Null: one bank.
        int (*controller_pak_banks)(int port) = nullptr;

        gpr entrypoint_address;
        void (*entrypoint)(uint8_t* rdram, recomp_context* context) = nullptr;

        void (*thread_create_callback)(uint8_t* rdram, recomp_context* context) = nullptr;

        void (*on_init_callback)(uint8_t* rdram, recomp_context* context) = nullptr;

        std::u8string stored_filename() const;
    };
    struct Version {
        int major = -1;
        int minor = -1;
        int patch = -1;
        std::string suffix;

        Version() = default;
        Version(int major, int minor, int patch, std::string suffix = std::string()) {
            this->major = major;
            this->minor = minor;
            this->patch = patch;
            this->suffix = suffix;
        }

        std::string to_string() const {
            return std::to_string(major) + "." + std::to_string(minor) + "." + std::to_string(patch) + suffix;
        }

        static bool from_string(const std::string& str, Version& out);

        auto operator<=>(const Version& rhs) const {
            if (major != rhs.major) {
                return major <=> rhs.major;
            }
            if (minor != rhs.minor) {
                return minor <=> rhs.minor;
            }
            return patch <=> rhs.patch;
        }

        bool is_null() const {
            return (major == -1) && (minor == -1) && (patch == -1) && suffix.empty();
        }
    };
    enum class RomValidationError {
        Good,
        FailedToOpen,
        NotARom,
        IncorrectRom,
        NotYet,
        IncorrectVersion,
        OtherError
    };
    void register_config_path(std::filesystem::path path);
    std::filesystem::path get_config_path();
    bool register_game(const recomp::GameEntry& entry);
    void check_all_stored_roms();
    bool load_stored_rom(const std::u8string& game_id);
    RomValidationError select_rom(const std::filesystem::path& rom_path, const std::u8string& game_id);
    bool is_rom_valid(const std::u8string& game_id);
    bool is_rom_loaded();
    void set_rom_contents(std::vector<uint8_t>&& new_rom);
    std::span<const uint8_t> get_rom();
    void do_rom_read(uint8_t* rdram, gpr ram_address, uint32_t physical_addr, size_t num_bytes);
    void do_rom_pio(uint8_t* rdram, gpr ram_address, uint32_t physical_addr);
    const Version& get_project_version();
    // The running game's GameEntry::controller_pak_ports, 0 before a game starts.
    uint8_t get_controller_pak_ports();
    // The running game's GameEntry::controller_pak_banks for a port, 1 when it has none.
    int get_controller_pak_banks(int port);

    /// Specify the input configuration to the recomp runtime.
    /// 
    /// The following callback fields are mandatory (i.e., fail on empty()):
    /// - `rsp_callbacks`
    /// - `renderer_callbacks`
    /// 
    struct Configuration {
        int argc = 0;
        char **argv = nullptr;
        Version project_version;
        ultramodern::renderer::WindowHandle window_handle;
        recomp::rsp::callbacks_t rsp_callbacks;
        ultramodern::renderer::callbacks_t renderer_callbacks;
        ultramodern::audio_callbacks_t audio_callbacks;
        ultramodern::input::callbacks_t input_callbacks;
        ultramodern::gfx_callbacks_t gfx_callbacks;
        ultramodern::events::callbacks_t events_callbacks;
        ultramodern::error_handling::callbacks_t error_handling_callbacks;
        ultramodern::threads::callbacks_t threads_callbacks;
        ultramodern::MessageQueueControl message_queue_control;
    };

    /// Start the recomp runtime.
    /// 
    /// This routine must be called only once and it must be called before
    /// `ultramodern::preinit`.
    /// 
    void start(const Configuration& cfg);

    SaveType get_save_type();
    bool eeprom_allowed();
    bool sram_allowed();
    bool flashram_allowed();

    void start_game(const std::u8string& game_id, const std::string& game_mode_id);
    std::u8string current_game_id();
    std::string current_mod_game_id();
}

namespace recomp {
    /// Starts the running game again from its boot, in the same window and with the same mods, as a console's reset does:
    /// its threads end, its RDRAM and overlays are what they were as it first started, and its entrypoint runs. What the
    /// save holds is kept, as a cartridge keeps it. Host state that recompiled code, patches or the program keep of the
    /// game (statics) isn't the runtime's: `before_boot` puts back what must be, called on the thread that restarts the
    /// game, after the last game thread has ended and before the entrypoint runs.
    ///
    /// Called from a game thread, it doesn't return: the thread ends by `ultramodern::thread_terminated`, which whatever
    /// catches it on the way must throw on.
    ///
    /// Only for a program that called `allow_restarts` before its game started, which keeps the boot's RDRAM (what isn't
    /// zero of it, 1-2 MB) for it; `false` if it didn't, with nothing done. RDRAM opened by `make_kuseg_accessible` isn't
    /// kept. LIBRECOMP_RESTART_GAME says a runtime has these.
    bool restart_game(uint8_t* rdram, std::function<void()> before_boot);
    void allow_restarts();
}
#define LIBRECOMP_RESTART_GAME 1

#endif
