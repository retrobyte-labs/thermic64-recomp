// Host-side runtime support for EU 2-Player Split-Screen (Phase 1-2 PoC).
//
// Keeps all split-screen state, RDRAM per-player context swapping, and
// dual-controller SDL input strictly isolated under eu/.
//
// MIPS C patches call the extern "C" functions below via eu/recomp/eu_syms.ld
// (0x8F002000+):
//   - pw64_split_enabled()     -> v0 = 1 if 2P split-screen enabled, else 0
//   - pw64_player_switch(idx)  -> swaps per-player EU RDRAM regions for slot idx (0 or 1)
//   - pw64_players_sync()      -> snapshots current live RDRAM regions into both slots (active = 0)
//   - pw64_active_player()     -> v0 = currently active player slot (0 or 1)
//   - pw64_split_pads(sep)     -> sep != 0: read one pad per player (2P flight)
//   - pw64_player_keep(idx)    -> keeps a copy of the slot as it is now
//   - pw64_player_reset(idx)   -> puts the kept copy back (free play restart of one player)

#include "pw64/splitscreen.h"

#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include <SDL.h>

#include "recomp.h"

namespace pw64::splitscreen {

namespace {

std::atomic<bool> g_split_enabled{ [] {
    const char* env = std::getenv("PW64_SPLIT");
    return env != nullptr && env[0] != '\0' && std::strcmp(env, "0") != 0;
}() };

std::atomic<bool> g_pads_separate{ false };

std::atomic<uint32_t> g_collision_mode{ [] {
    const char* env = std::getenv("PW64_SPLIT_COLLISION");
    if (env != nullptr && env[0] != '\0') {
        if (std::strcmp(env, "0") == 0 || std::strcmp(env, "off") == 0) return 0u;
        if (std::strcmp(env, "2") == 0 || std::strcmp(env, "crash") == 0) return 2u;
        return 1u;
    }
    return 1u;  // Default: Bounce
}() };

// ---------------------------------------------------------------------------
//  Per-player EU RDRAM context swap table (Hang Glider Phase 0-2 PoC)
//
//  Every region is verified directly from eu/thermic64.eu.elf disassembly
//  and is strictly 4-byte aligned in both start address and size, so raw
//  memcpy on librecomp's word-swapped RDRAM buffer is 100% endian-safe.
// ---------------------------------------------------------------------------
struct SwapRegion {
    uint32_t vram;
    uint32_t size;
};

constexpr SwapRegion kEuSwapRegions[] = {
    { 0x80366804u, 0x008Cu },  // game.c: D_80362698.unkC[0] (Unk80362690_Unk0)
    { 0x8036B860u, 0x001Cu },  // game.c: D_803676F0..D_80367708 (all 7 vehicle Data* pointers)
    { 0x80352438u, 0x0080u },  // code_51E30.c: blend tree D_8034E788..D_8034E804
    // Hang Glider
    { 0x8036BBB0u, 0x0514u },  // hang_glider0.c: D_80367A40..D_80367DA0 + D_80367F50
    { 0x803530A0u, 0x0008u },  // hang_glider0.c: D_8034F1B0, D_8034F1B4
    { 0x8036C210u, 0x0270u },  // hang_glider2.c: D_803680A0..D_8036830C
    { 0x803530B0u, 0x0008u },  // hang_glider2.c: D_8034F1C0, D_8034F1C4
    { 0x8036C480u, 0x0008u },  // hang_glider_sound.c: sHgSoundEventCbInfo
    // Rocket Belt
    { 0x80375290u, 0x0510u },  // code_AE460.c: D_80371120, D_803712D0, D_80371480
    { 0x80353C60u, 0x000Cu },  // code_AE460.c: D_8034FBA0, D_8034FBA4, D_8034FBA8
    { 0x803757A0u, 0x0254u },  // rocket_belt.c: D_80371630..D_80371880
    { 0x80375A00u, 0x0008u },  // rocket_belt_sound.c: sRbSoundEventCbInfo
    // Gyrocopter
    { 0x8036C4E0u, 0x0510u },  // code_7C4C0.c: D_80368370, D_80368520, D_803686D0
    { 0x80353260u, 0x0008u },  // code_7C4C0.c: D_8034F370, D_8034F374
    { 0x80353270u, 0x0008u },  // code_7CF30.c: D_8034F380, D_8034F384
    { 0x8036D1E0u, 0x0250u },  // gyrocopter.c: D_80369070, D_80369178
    { 0x8036D6ECu, 0x0004u },  // gyrocopter.c: D_8036957C, D_8036957E
    { 0x8036DFC0u, 0x0008u },  // gyrocopter_sound.c: D_80369E50
    // Birdman
    { 0x8035D544u, 0x0004u },  // birdman0.c: D_803593E4 (camera look flag)
    { 0x80352684u, 0x000Cu },  // birdman2.c: D_8034E9D4 (Vec3F)
    { 0x8035D550u, 0x0250u },  // birdman2.c: D_803593F0, D_803594F8, D_8035963C
    // Cannonball
    { 0x803526A0u, 0x0014u },  // cannonball.c: D_8034E9F0..D_8034EA00
    { 0x803526C0u, 0x0018u },  // code_60020.c: D_8034EA10..D_8034EA24
    { 0x8035DBE4u, 0x0154u },  // cannonball.c + code_60020.c: D_80359A84..D_80359AD0(+0x108)
    { 0x8035DD40u, 0x0008u },  // cbsound.c: D_80359BE0
    // Sky Diving
    { 0x80375AD0u, 0x01E4u },  // skydiving.c: D_80371960..D_8037196C, D_80371970[4], D_80371B40
    { 0x80375CC0u, 0x0108u },  // code_BA190.c: D_80371B50
    { 0x80375E20u, 0x0008u },  // sdsound.c: D_80371CB0
    // Shared per-player subsystems (Shadow, Camera, HUD, Scoring)
    { 0x80354520u, 0x001Cu },  // shadow.c: D_80350460..D_80350478
    { 0x80352690u, 0x0008u },  // camera.c: D_8034E9E0, D_8034E9E4
    { 0x8035DB84u, 0x0004u },  // camera.c: D_80359A24
    { 0x803538E0u, 0x0008u },  // hud.c: D_8034F910, D_8034F914
    { 0x80370718u, 0x0C80u },  // hud.c: sHudState (0xC7C) + D_8036D224
    { 0x80353C90u, 0x0004u },  // code_B2900.c: D_8034FBD0 (current player Unk80364210*)
};

constexpr size_t compute_total_swap_bytes() {
    size_t total = 0;
    for (const auto& r : kEuSwapRegions) {
        total += r.size;
    }
    return total;
}

constexpr size_t kTotalSwapBytes = compute_total_swap_bytes();
constexpr int kMaxPlayers = 2;

std::array<std::array<uint8_t, kTotalSwapBytes>, kMaxPlayers> g_player_slots{};
// Each player's context as it was right after the start (free play restarts one player).
std::array<std::array<uint8_t, kTotalSwapBytes>, kMaxPlayers> g_start_slots{};
std::array<bool, kMaxPlayers> g_start_kept{};
bool g_slots_initialized = false;
int g_active_player = 0;

void save_live_to_slot(const uint8_t* rdram, int slot) {
    uint8_t* dst = g_player_slots[slot].data();
    for (const auto& r : kEuSwapRegions) {
        const uint32_t phys = r.vram & 0x1FFFFFFFu;
        std::memcpy(dst, rdram + phys, r.size);
        dst += r.size;
    }
}

void load_slot_to_live(uint8_t* rdram, int slot) {
    const uint8_t* src = g_player_slots[slot].data();
    for (const auto& r : kEuSwapRegions) {
        const uint32_t phys = r.vram & 0x1FFFFFFFu;
        std::memcpy(rdram + phys, src, r.size);
        src += r.size;
    }
}

// ---------------------------------------------------------------------------
//  Dual-controller SDL input + keyboard fallback (P1: Arrows, P2: WASD)
// ---------------------------------------------------------------------------
enum : uint16_t {
    BTN_A       = 0x8000,
    BTN_B       = 0x4000,
    BTN_Z       = 0x2000,
    BTN_START   = 0x1000,
    BTN_DUP     = 0x0800,
    BTN_DDOWN   = 0x0400,
    BTN_DLEFT   = 0x0200,
    BTN_DRIGHT  = 0x0100,
    BTN_L       = 0x0020,
    BTN_R       = 0x0010,
    BTN_CUP     = 0x0008,
    BTN_CDOWN   = 0x0004,
    BTN_CLEFT   = 0x0002,
    BTN_CRIGHT  = 0x0001,
};

float normalize_axis(Sint16 value) {
    constexpr float kDeadzone = 0.12f;
    const float norm = static_cast<float>(value) / 32767.0f;
    if (norm > -kDeadzone && norm < kDeadzone) {
        return 0.0f;
    }
    const float sign = norm < 0.0f ? -1.0f : 1.0f;
    return sign * (std::abs(norm) - kDeadzone) / (1.0f - kDeadzone);
}

SDL_GameController* find_controller_by_slot(int slot) {
    int found = 0;
    const int n = SDL_NumJoysticks();
    for (int i = 0; i < n; ++i) {
        if (!SDL_IsGameController(i)) {
            continue;
        }
        SDL_GameController* pad = SDL_GameControllerFromInstanceID(SDL_JoystickGetDeviceInstanceID(i));
        if (pad == nullptr) {
            pad = SDL_GameControllerOpen(i);
        }
        if (pad == nullptr || !SDL_GameControllerGetAttached(pad)) {
            continue;
        }
        if (found == slot) {
            return pad;
        }
        ++found;
    }
    return nullptr;
}

void read_sdl_pad(SDL_GameController* pad, uint16_t* buttons, float* x, float* y) {
    if (pad == nullptr) {
        return;
    }
    struct { SDL_GameControllerButton sdl; uint16_t n64; } map[] = {
        { SDL_CONTROLLER_BUTTON_A,             BTN_A },
        { SDL_CONTROLLER_BUTTON_X,             BTN_B },
        { SDL_CONTROLLER_BUTTON_B,             BTN_B },
        { SDL_CONTROLLER_BUTTON_START,         BTN_START },
        { SDL_CONTROLLER_BUTTON_LEFTSHOULDER,  BTN_L },
        { SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, BTN_R },
        { SDL_CONTROLLER_BUTTON_DPAD_UP,       BTN_DUP },
        { SDL_CONTROLLER_BUTTON_DPAD_DOWN,     BTN_DDOWN },
        { SDL_CONTROLLER_BUTTON_DPAD_LEFT,     BTN_DLEFT },
        { SDL_CONTROLLER_BUTTON_DPAD_RIGHT,    BTN_DRIGHT },
    };
    for (const auto& entry : map) {
        if (SDL_GameControllerGetButton(pad, entry.sdl)) {
            *buttons |= entry.n64;
        }
    }
    if (SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_TRIGGERLEFT) > 8000) {
        *buttons |= BTN_Z;
    }
    if (SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > 8000) {
        *buttons |= BTN_R;
    }
    const Sint16 cx = SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_RIGHTX);
    const Sint16 cy = SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_RIGHTY);
    if (cx < -16000) *buttons |= BTN_CLEFT;
    if (cx >  16000) *buttons |= BTN_CRIGHT;
    if (cy < -16000) *buttons |= BTN_CUP;
    if (cy >  16000) *buttons |= BTN_CDOWN;

    const float sx = normalize_axis(SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_LEFTX));
    const float sy = -normalize_axis(SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_LEFTY));
    if (sx != 0.0f) *x = sx;
    if (sy != 0.0f) *y = sy;
}

}  // namespace

bool is_enabled() {
    return g_split_enabled.load(std::memory_order_relaxed);
}

void set_enabled(bool enabled) {
    const bool prev = g_split_enabled.exchange(enabled, std::memory_order_relaxed);
    if (prev != enabled) {
        std::fprintf(stderr, "[pw64-split] 2-Player Split-Screen %s\n", enabled ? "ENABLED" : "DISABLED");
        std::fflush(stderr);
    }
}

bool pads_separate() {
    return g_pads_separate.load(std::memory_order_relaxed);
}

void set_pads_separate(bool separate) {
    g_pads_separate.store(separate, std::memory_order_relaxed);
}

CollisionMode get_collision_mode() {
    const uint32_t v = g_collision_mode.load(std::memory_order_relaxed);
    return (v <= 2u) ? static_cast<CollisionMode>(v) : CollisionMode::Bounce;
}

void set_collision_mode(CollisionMode mode) {
    uint32_t v = static_cast<uint32_t>(mode);
    if (v > 2u) v = 1u;
    const uint32_t prev = g_collision_mode.exchange(v, std::memory_order_relaxed);
    if (prev != v) {
        static const char* kNames[3] = { "Off", "Bounce", "Crash" };
        std::fprintf(stderr, "[pw64-split] 2P Player Collision: %s\n", kNames[v]);
        std::fflush(stderr);
    }
}

bool get_input(int controller_num, uint16_t* buttons, float* x, float* y) {
    if (controller_num < 0 || controller_num >= kMaxPlayers) {
        return false;
    }

    uint16_t pressed = 0;
    float stick_x = 0.0f;
    float stick_y = 0.0f;

    SDL_GameController* pad = pads_separate() ? find_controller_by_slot(controller_num) : nullptr;
    read_sdl_pad(pad, &pressed, &stick_x, &stick_y);

    const Uint8* keys = SDL_GetKeyboardState(nullptr);
    if (keys != nullptr) {
        if (controller_num == 0) {
            if (keys[SDL_SCANCODE_X])      pressed |= BTN_A;
            if (keys[SDL_SCANCODE_C])      pressed |= BTN_B;
            if (keys[SDL_SCANCODE_Z])      pressed |= BTN_Z;
            if (keys[SDL_SCANCODE_V])      pressed |= BTN_L;
            if (keys[SDL_SCANCODE_RETURN]) pressed |= BTN_START;
            if (keys[SDL_SCANCODE_I])      pressed |= BTN_CUP;
            if (keys[SDL_SCANCODE_K])      pressed |= BTN_CDOWN;
            if (keys[SDL_SCANCODE_J])      pressed |= BTN_CLEFT;
            if (keys[SDL_SCANCODE_L])      pressed |= BTN_CRIGHT;
            if (keys[SDL_SCANCODE_LEFT])   stick_x = -1.0f;
            if (keys[SDL_SCANCODE_RIGHT])  stick_x =  1.0f;
            if (keys[SDL_SCANCODE_UP])     stick_y =  1.0f;
            if (keys[SDL_SCANCODE_DOWN])   stick_y = -1.0f;
        } else if (controller_num == 1) {
            // Player 2 keyboard fallback (WASD + Space/E/Q) for testing without 2 pads.
            if (keys[SDL_SCANCODE_SPACE])  pressed |= BTN_A;
            if (keys[SDL_SCANCODE_LSHIFT]) pressed |= BTN_B;
            if (keys[SDL_SCANCODE_E])      pressed |= BTN_Z;
            if (keys[SDL_SCANCODE_Q])      pressed |= BTN_R;
            if (keys[SDL_SCANCODE_R])      pressed |= BTN_L;
            if (keys[SDL_SCANCODE_A])      stick_x = -1.0f;
            if (keys[SDL_SCANCODE_D])      stick_x =  1.0f;
            if (keys[SDL_SCANCODE_W])      stick_y =  1.0f;
            if (keys[SDL_SCANCODE_S])      stick_y = -1.0f;
        }
    }

    *buttons = pressed;
    *x = stick_x;
    *y = stick_y;
    return true;
}

}  // namespace pw64::splitscreen

extern "C" {

void pw64_split_enabled(uint8_t* rdram, recomp_context* ctx) {
    (void)rdram;
    ctx->r2 = pw64::splitscreen::is_enabled() ? 1 : 0;
}

void pw64_players_sync(uint8_t* rdram, recomp_context* ctx) {
    (void)ctx;
    pw64::splitscreen::save_live_to_slot(rdram, 0);
    pw64::splitscreen::g_player_slots[1] = pw64::splitscreen::g_player_slots[0];
    pw64::splitscreen::g_active_player = 0;
    pw64::splitscreen::g_slots_initialized = true;
    pw64::splitscreen::g_start_kept = {};
}

void pw64_player_switch(uint8_t* rdram, recomp_context* ctx) {
    const int target = static_cast<int>(ctx->r4);
    if (target < 0 || target >= pw64::splitscreen::kMaxPlayers) {
        return;
    }
    if (!pw64::splitscreen::g_slots_initialized) {
        pw64::splitscreen::save_live_to_slot(rdram, 0);
        pw64::splitscreen::g_player_slots[1] = pw64::splitscreen::g_player_slots[0];
        pw64::splitscreen::g_active_player = 0;
        pw64::splitscreen::g_slots_initialized = true;
    }
    if (target == pw64::splitscreen::g_active_player) {
        return;
    }
    pw64::splitscreen::save_live_to_slot(rdram, pw64::splitscreen::g_active_player);
    pw64::splitscreen::load_slot_to_live(rdram, target);
    pw64::splitscreen::g_active_player = target;
}

// Keep a copy of a player's context, to go back to it with pw64_player_reset().
void pw64_player_keep(uint8_t* rdram, recomp_context* ctx) {
    namespace split = pw64::splitscreen;
    const int target = static_cast<int>(ctx->r4);
    if (!split::g_slots_initialized || target < 0 || target >= split::kMaxPlayers) {
        return;
    }
    if (target == split::g_active_player) {
        split::save_live_to_slot(rdram, target);
    }
    split::g_start_slots[target] = split::g_player_slots[target];
    split::g_start_kept[target] = true;
}

void pw64_player_reset(uint8_t* rdram, recomp_context* ctx) {
    namespace split = pw64::splitscreen;
    const int target = static_cast<int>(ctx->r4);
    if (target < 0 || target >= split::kMaxPlayers || !split::g_start_kept[target]) {
        return;
    }
    split::g_player_slots[target] = split::g_start_slots[target];
    if (target == split::g_active_player) {
        split::load_slot_to_live(rdram, target);
    }
}

void pw64_active_player(uint8_t* rdram, recomp_context* ctx) {
    (void)rdram;
    ctx->r2 = pw64::splitscreen::g_active_player;
}

void pw64_set_split_enabled(uint8_t* rdram, recomp_context* ctx) {
    (void)rdram;
    const char* env = std::getenv("PW64_SPLIT");
    if (env != nullptr && env[0] != '\0') {
        pw64::splitscreen::set_enabled(std::strcmp(env, "0") != 0);
        return;
    }
    pw64::splitscreen::set_enabled(ctx->r4 != 0);
}

void pw64_split_pads(uint8_t* rdram, recomp_context* ctx) {
    (void)rdram;
    pw64::splitscreen::set_pads_separate(ctx->r4 != 0);
}

void pw64_split_collision_mode(uint8_t* rdram, recomp_context* ctx) {
    (void)rdram;
    ctx->r2 = static_cast<uint32_t>(pw64::splitscreen::get_collision_mode());
}

}  // extern "C"
