// Isolated graphics modernization & Monkey-Island-style live toggle for
// Thermic64: Recompiled.
//
// Keeps 0 upstream edits and 0 overlap with the split-screen branch:
//   - Registers native RT64 HD texture pack support (.rtz / rt64.json) via
//     librecomp's mod content/container API so texture packs appear in the
//     existing Mods tab and can be toggled at runtime.
//   - Adds a dedicated "GFX" config tab (gfx_modern.json) with instant apply.
//   - Provides a 1-frame live switch (F5 on keyboard, L3 on controller / Steam
//     Deck) between Classic (1996 N64: 320x240, 4:3, no MSAA, HD packs off)
//     and Modern (native display resolution, widescreen, AA, HD packs on)
//     without touching gameplay state or modifying graphics.json.

#include "pw64/gfx_modern.h"
#include "pw64/frontend.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_set>

#if defined(__linux__)
#   include <sys/syscall.h>
#   include <unistd.h>
#endif

#include <SDL.h>

#include <librecomp/config.hpp>
#include <librecomp/mods.hpp>
#include <recompinput/input_state.h>
#include <recompui/config.h>
#include <recompui/renderer.h>
#include <ultramodern/config.hpp>

namespace pw64::gfx_modern {

namespace {

constexpr const char* kTabId               = "gfx_modern";
constexpr const char* kOptMode             = "graphics_mode";
constexpr const char* kOptClassicAspect    = "classic_aspect";
constexpr const char* kOptClassicFramerate = "classic_framerate";
constexpr const char* kOptControllerHotkey = "controller_hotkey";

enum class ClassicAspect : uint32_t {
    Original4x3    = 0,
    KeepWidescreen = 1,
};

enum class ClassicFramerate : uint32_t {
    OriginalN64     = 0,
    KeepDisplayRate = 1,
};

enum class ControllerHotkey : uint32_t {
    LeftStickClick = 0,
    Disabled       = 1,
};

std::mutex g_mutex;
std::unordered_set<std::string> g_enabled_texture_packs;

ultramodern::renderer::GraphicsConfig g_saved_modern_config{};
bool g_has_saved_modern = false;
std::atomic<bool> g_finalized{ false };
std::atomic<bool> g_updating_option{ false };

std::atomic<uint32_t> g_mode{ static_cast<uint32_t>(Mode::Modern) };
std::atomic<uint32_t> g_classic_aspect{ static_cast<uint32_t>(ClassicAspect::Original4x3) };
std::atomic<uint32_t> g_classic_framerate{ static_cast<uint32_t>(ClassicFramerate::OriginalN64) };
std::atomic<uint32_t> g_controller_hotkey{ static_cast<uint32_t>(ControllerHotkey::LeftStickClick) };

// Edge-detection state for live hotkeys (main thread only).
bool g_prev_f5_down = false;
bool g_prev_l3_down = false;

void on_texture_pack_enabled(recomp::mods::ModContext& context, const recomp::mods::ModHandle& mod) {
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_enabled_texture_packs.insert(mod.manifest.mod_id);
    }
    recompui::renderer::enable_texture_pack(context, mod);
    if (static_cast<Mode>(g_mode.load()) == Mode::Classic) {
        recompui::renderer::secondary_disable_texture_pack(mod.manifest.mod_id);
    }
    std::fprintf(stderr, "[pw64][gfx] texture pack enabled: %s (mode=%s)\n",
                 mod.manifest.mod_id.c_str(),
                 static_cast<Mode>(g_mode.load()) == Mode::Classic ? "classic/bypassed" : "modern/active");
    std::fflush(stderr);
}

void on_texture_pack_disabled(recomp::mods::ModContext&, const recomp::mods::ModHandle& mod) {
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_enabled_texture_packs.erase(mod.manifest.mod_id);
    }
    recompui::renderer::disable_texture_pack(mod);
    std::fprintf(stderr, "[pw64][gfx] texture pack disabled: %s\n", mod.manifest.mod_id.c_str());
    std::fflush(stderr);
}

void on_texture_packs_reordered(recomp::mods::ModContext&) {
    recompui::renderer::trigger_texture_pack_update();
}

void register_texture_pack_support() {
    static bool s_registered = false;
    if (s_registered) {
        return;
    }
    s_registered = true;

    recomp::mods::ModContentType texture_pack_type{};
    texture_pack_type.content_filename = "rt64.json";
    texture_pack_type.allow_runtime_toggle = true;
    texture_pack_type.on_enabled = on_texture_pack_enabled;
    texture_pack_type.on_disabled = on_texture_pack_disabled;
    texture_pack_type.on_reordered = on_texture_packs_reordered;

    const recomp::mods::ModContentTypeId type_id =
        recomp::mods::register_mod_content_type(texture_pack_type);
    const bool ok = recomp::mods::register_mod_container_type("rtz", { type_id }, false);
    std::fprintf(stderr, "[pw64][gfx] registered RT64 texture pack support (.rtz / rt64.json): %s\n",
                 ok ? "ok" : "failed");
    std::fflush(stderr);
}

ultramodern::renderer::GraphicsConfig build_classic_config(
        const ultramodern::renderer::GraphicsConfig& base) {
    ultramodern::renderer::GraphicsConfig cfg = base;
    cfg.res_option = ultramodern::renderer::Resolution::Original;
    cfg.ds_option = 1;
    cfg.msaa_option = ultramodern::renderer::Antialiasing::None;
    cfg.hpfb_option = ultramodern::renderer::HighPrecisionFramebuffer::Off;

    if (static_cast<ClassicAspect>(g_classic_aspect.load()) == ClassicAspect::Original4x3) {
        cfg.ar_option = ultramodern::renderer::AspectRatio::Original;
        cfg.hr_option = ultramodern::renderer::HUDRatioMode::Original;
    }
    if (static_cast<ClassicFramerate>(g_classic_framerate.load()) == ClassicFramerate::OriginalN64) {
        cfg.rr_option = ultramodern::renderer::RefreshRate::Original;
    }
    return cfg;
}

void sync_texture_packs_for_mode(Mode mode) {
    std::unordered_set<std::string> packs_copy;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        packs_copy = g_enabled_texture_packs;
    }
    for (const std::string& mod_id : packs_copy) {
        if (mode == Mode::Classic) {
            recompui::renderer::secondary_disable_texture_pack(mod_id);
        } else {
            recompui::renderer::secondary_enable_texture_pack(mod_id);
        }
    }
}

void apply_mode_internal(Mode target, bool capture_modern_if_leaving) {
    const Mode prev = static_cast<Mode>(g_mode.load());
    const ultramodern::renderer::GraphicsConfig live = ultramodern::renderer::get_graphics_config();

    ultramodern::renderer::GraphicsConfig next = live;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (capture_modern_if_leaving && prev == Mode::Modern) {
            g_saved_modern_config = live;
            g_has_saved_modern = true;
        }
        if (target == Mode::Classic) {
            if (!g_has_saved_modern) {
                g_saved_modern_config = live;
                g_has_saved_modern = true;
            }
            next = build_classic_config(g_saved_modern_config);
            // Always preserve current window/API/dev settings so toggling never flickers fullscreen.
            next.wm_option = live.wm_option;
            next.api_option = live.api_option;
            next.developer_mode = live.developer_mode;
        } else {
            if (g_has_saved_modern) {
                next = g_saved_modern_config;
                next.wm_option = live.wm_option;
                next.api_option = live.api_option;
                next.developer_mode = live.developer_mode;
            }
        }
    }

    g_mode.store(static_cast<uint32_t>(target));
    ultramodern::renderer::set_graphics_config(next);
    sync_texture_packs_for_mode(target);

    std::fprintf(stderr, "[pw64][gfx] active mode: %s (res=%d, ar=%d, msaa=%d, rr=%d)\n",
                 target == Mode::Classic ? "CLASSIC (1996 N64)" : "MODERN (Native HD)",
                 static_cast<int>(next.res_option),
                 static_cast<int>(next.ar_option),
                 static_cast<int>(next.msaa_option),
                 static_cast<int>(next.rr_option));
    std::fflush(stderr);
}

}  // namespace

void init() {
    register_texture_pack_support();

    auto& gfx_tab = recompui::config::create_config_tab("GFX", kTabId, false);

    gfx_tab.add_enum_option(
        kOptMode,
        "Graphics Mode",
        "Live toggle between Modern (native resolution, widescreen, AA, HD texture packs) "
        "and Classic (1996 N64 240p look). Press F5 or L3 (Left Stick Click) in-game to switch instantly.",
        {
            { Mode::Modern,  "modern",  "Modern (HD)" },
            { Mode::Classic, "classic", "Classic (1996)" },
        },
        Mode::Modern);

    gfx_tab.add_enum_option(
        kOptClassicAspect,
        "Classic Aspect Ratio",
        "Controls whether Classic mode switches back to authentic 4:3 or keeps the current widescreen view.",
        {
            { ClassicAspect::Original4x3,    "original_4x3",    "Original 4:3" },
            { ClassicAspect::KeepWidescreen, "keep_widescreen", "Keep Widescreen" },
        },
        ClassicAspect::Original4x3);

    gfx_tab.add_enum_option(
        kOptClassicFramerate,
        "Classic Framerate",
        "Controls whether Classic mode returns to original N64 frame pacing or keeps smooth display interpolation.",
        {
            { ClassicFramerate::OriginalN64,     "original",     "Original N64" },
            { ClassicFramerate::KeepDisplayRate, "keep_display", "Keep Display Rate" },
        },
        ClassicFramerate::OriginalN64);

    gfx_tab.add_enum_option(
        kOptControllerHotkey,
        "Controller Toggle Hotkey",
        "Gamepad button for instant Classic/Modern switching during flight (keyboard F5 always works).",
        {
            { ControllerHotkey::LeftStickClick, "l3",       "L3 (Left Stick)" },
            { ControllerHotkey::Disabled,       "disabled", "Disabled" },
        },
        ControllerHotkey::LeftStickClick);

    gfx_tab.add_option_change_callback(
        kOptMode,
        [](recomp::config::ConfigValueVariant value, recomp::config::ConfigValueVariant,
           recomp::config::OptionChangeContext ctx) {
            if (g_updating_option.load()) {
                return;
            }
            if (const uint32_t* v = std::get_if<uint32_t>(&value)) {
                const Mode target = (*v == static_cast<uint32_t>(Mode::Classic)) ? Mode::Classic : Mode::Modern;
                if (ctx == recomp::config::OptionChangeContext::Load || !g_finalized.load()) {
                    g_mode.store(static_cast<uint32_t>(target));
                    return;
                }
                if (ctx == recomp::config::OptionChangeContext::Permanent) {
                    apply_mode_internal(target, true);
                }
            }
        });

    gfx_tab.add_option_change_callback(
        kOptClassicAspect,
        [](recomp::config::ConfigValueVariant value, recomp::config::ConfigValueVariant,
           recomp::config::OptionChangeContext ctx) {
            if (const uint32_t* v = std::get_if<uint32_t>(&value)) {
                g_classic_aspect.store(*v);
                if (g_finalized.load() && ctx == recomp::config::OptionChangeContext::Permanent &&
                    current_mode() == Mode::Classic) {
                    apply_mode_internal(Mode::Classic, false);
                }
            }
        });

    gfx_tab.add_option_change_callback(
        kOptClassicFramerate,
        [](recomp::config::ConfigValueVariant value, recomp::config::ConfigValueVariant,
           recomp::config::OptionChangeContext ctx) {
            if (const uint32_t* v = std::get_if<uint32_t>(&value)) {
                g_classic_framerate.store(*v);
                if (g_finalized.load() && ctx == recomp::config::OptionChangeContext::Permanent &&
                    current_mode() == Mode::Classic) {
                    apply_mode_internal(Mode::Classic, false);
                }
            }
        });

    gfx_tab.add_option_change_callback(
        kOptControllerHotkey,
        [](recomp::config::ConfigValueVariant value, recomp::config::ConfigValueVariant,
           recomp::config::OptionChangeContext) {
            if (const uint32_t* v = std::get_if<uint32_t>(&value)) {
                g_controller_hotkey.store(*v);
            }
        });
}

void on_config_finalized() {
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_saved_modern_config = ultramodern::renderer::get_graphics_config();
        g_has_saved_modern = true;
    }
    g_finalized.store(true);

    Mode initial_mode = static_cast<Mode>(g_mode.load());
    if (const char* env = std::getenv("PW64_GFX_MODE")) {
        const std::string_view val{ env };
        if (val == "classic" || val == "Classic" || val == "1") {
            initial_mode = Mode::Classic;
        } else if (val == "modern" || val == "Modern" || val == "0") {
            initial_mode = Mode::Modern;
        }
    }

    if (initial_mode == Mode::Classic) {
        apply_mode_internal(Mode::Classic, false);
    } else {
        std::fprintf(stderr, "[pw64][gfx] ready in MODERN mode (press F5 or L3 to toggle Classic 1996)\n");
        std::fflush(stderr);
    }
}

void poll_hotkey() {
#if defined(__linux__)
    static thread_local const bool s_is_main_thread =
        (::getpid() == static_cast<pid_t>(::syscall(SYS_gettid)));
    if (!s_is_main_thread) {
        return;
    }
#endif
    if (!g_finalized.load()) {
        return;
    }

    const bool f5_down = recompinput::get_input_digital(
        0, recompinput::InputField::keyboard(SDL_SCANCODE_F5));

    bool l3_down = false;
    if (static_cast<ControllerHotkey>(g_controller_hotkey.load()) == ControllerHotkey::LeftStickClick) {
        l3_down = recompinput::get_input_digital(
            0, recompinput::InputField::controller_digital(SDL_CONTROLLER_BUTTON_LEFTSTICK));
    }

    const bool f5_pressed = f5_down && !g_prev_f5_down;
    const bool l3_pressed = l3_down && !g_prev_l3_down;
    g_prev_f5_down = f5_down;
    g_prev_l3_down = l3_down;

    if ((f5_pressed || l3_pressed) && !pw64::frontend::capturing_input()) {
        toggle_mode();
    }
}

Mode current_mode() {
    return static_cast<Mode>(g_mode.load());
}

void set_mode(Mode mode, bool persist) {
    apply_mode_internal(mode, true);

    if (persist && g_finalized.load()) {
        g_updating_option.store(true);
        try {
            auto& cfg = recompui::config::get_config(kTabId);
            cfg.update_option_value(kOptMode, static_cast<uint32_t>(mode));
            cfg.save_config();
        } catch (...) {
        }
        g_updating_option.store(false);
    }
}

void toggle_mode() {
    const Mode next = (current_mode() == Mode::Modern) ? Mode::Classic : Mode::Modern;
    set_mode(next, true);
}

}  // namespace pw64::gfx_modern
