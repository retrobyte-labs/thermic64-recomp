#ifndef PW64_EU_GFX_MODERN_H
#define PW64_EU_GFX_MODERN_H

#include <cstdint>

namespace pw64::gfx_modern {

enum class Mode : uint32_t {
    Modern  = 0,
    Classic = 1,
};

// Registers RT64 HD texture pack mod support (.rtz / rt64.json) with librecomp
// and creates the dedicated "GFX" settings tab (gfx_modern.json).
// Must be called during pw64::frontend::init() before recompui::config::finalize().
void init();

// Captures the finalized Modern GraphicsConfig baseline and applies the active
// mode (including optional PW64_GFX_MODE=classic|modern override).
// Must be called right after recompui::config::finalize() and first-run defaults.
void on_config_finalized();

// Polls the live Classic <-> Modern toggle hotkey (Keyboard F5, Controller L3).
// Call once per frame on the main thread from poll_input().
void poll_hotkey();

// Returns the currently active graphics mode.
Mode current_mode();

// Switches mode immediately (within the next rendered frame) and persists the
// selection to gfx_modern.json.
void set_mode(Mode mode, bool persist = true);

// Toggles between Modern (Native HD + Widescreen + HD Texture Packs) and
// Classic (320x240, 4:3, No MSAA, Original Textures).
void toggle_mode();

}  // namespace pw64::gfx_modern

#endif  // PW64_EU_GFX_MODERN_H
