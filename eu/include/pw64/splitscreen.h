#ifndef PW64_EU_SPLITSCREEN_H
#define PW64_EU_SPLITSCREEN_H

#include <cstdint>

namespace pw64::splitscreen {

// Whether 2-player split-screen is enabled.
// Controlled by the RecompFrontend General tab, the title menu, or PW64_SPLIT=1.
bool is_enabled();
void set_enabled(bool enabled);

// Player-to-player collision mode in 2P split-screen.
// Controlled by the RecompFrontend General tab or PW64_SPLIT_COLLISION=0|1|2.
enum class CollisionMode : uint32_t {
    Off = 0,
    Bounce = 1,
    Crash = 2,
};
CollisionMode get_collision_mode();
void set_collision_mode(CollisionMode mode);

// Whether two players are flying on this machine right now, so that each needs a
// pad of their own. Everywhere else (menus, online) P1 is read like in single
// player: every pad together, with the bindings of the Controls tab.
bool pads_separate();
void set_pads_separate(bool separate);

// Reads input for controller_num (0 = P1, 1 = P2) when split-screen is active.
// While the pads are not separate, only P2's keyboard fallback is read here.
// Supports 2 SDL gamepads automatically (Pad 0 -> P1, Pad 1 -> P2) plus
// keyboard fallback (Arrows/X/C/Z/Enter -> P1, WASD/Space/Shift/Tab -> P2)
// so single-machine testing works even with 0 or 1 gamepad connected.
bool get_input(int controller_num, uint16_t* buttons, float* x, float* y);

}  // namespace pw64::splitscreen

#endif  // PW64_EU_SPLITSCREEN_H
