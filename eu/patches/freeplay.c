// Free play (see freeplay.h). One or two players, every vehicle but the
// cannonball. The split-screen frame loop and the setup loop are in splitscreen.c.

#include "freeplay.h"
#include "freerockets.h"
#include "splitscreen.h"

#include <uv_chan.h>
#include <uv_clocks.h>
#include <uv_controller.h>
#include <uv_font.h>
#include <uv_geometry.h>
#include <uv_graphics.h>
#include <uv_math.h>
#include <uv_memory.h>
#include <uv_string.h>

#include "app/birdman.h"
#include "app/bonus.h"
#include "app/camera.h"
#include "app/demo.h"
#include "app/environment.h"
#include "app/gyrocopter.h"
#include "app/hang_glider.h"
#include "app/hud.h"
#include "app/jumble_hopper.h"
#include "app/level.h"
#include "app/menu.h"
#include "app/menu_utils.h"
#include "app/proxanim.h"
#include "app/rocket_belt.h"
#include "app/skydiving.h"
#include "app/smoke.h"
#include "app/snd.h"
#include "app/task.h"
#include "app/wind_objects.h"
#include "app/code_51E30.h"
#include "app/code_61A60.h"
#include "app/code_66160.h"
#include "app/code_7FE00.h"
#include "app/code_B2900.h"
#include "app/code_D2B10.h"

extern Unk80362690* D_80362690;
extern Camera D_80362E88[1];
extern HangGliderData* D_803676F0;
extern GyrocopterData* D_803676F4;
extern RocketBeltData* D_803676F8;
extern SkyDivingData* D_80367700;
extern BirdmanData* D_80367704;
extern JumbleHopperData* D_80367708;
extern f32 D_8034F850;
extern f32 D_8034F854;
extern ControllerInfo gControllerInfo[UV_MAX_CONTROLLERS];

// Title screen state (splitscreen.c), only the camera spline time is used here.
extern void* D_80378CE0;
extern void func_80343B5C(void);

void func_802EBBB8(void);
s32 func_8032CC44(Unk80362690* arg0);
void func_8032D51C(s32 arg0);
void func_80344258(u8 arg0);
void func_802EEB00(HangGliderData* arg0, u8 arg1);
void func_802F041C(HangGliderData* arg0);
void func_802F50CC(GyrocopterData* arg0);
void func_802F56B4(GyrocopterData* arg0, u8 arg1);
void func_802F764C(GyrocopterData* arg0);
void func_80325E1C(RocketBeltData* arg0);
void func_803273C8(RocketBeltData* arg0, u8 arg1);
void func_802CAA90(s32 objId);

#define FREE_END_SECONDS 3.5f
#define FREE_END_SKIP_AFTER 1.0f
// A hit that costs points in a flight test: restart after this time, so the
// bounce is still seen.
#define FREE_HIT_SECONDS 1.5f
// Contacts right after the start do not count.
#define FREE_HIT_GRACE 2.0f
// The rocket belt also "costs points" for putting the feet down outside the
// landing pad. Below this speed it is no crash.
#define FREE_BELT_HIT_SPEED 5.0f

#define FREE_ISLANDS 4
#define FREE_VEHICLES 6
#define FREE_PILOTS 6
#define FREE_MAX_ROWS 4
#define FREE_PLAYERS 2
// Size of D_80362748[0] and of the second player's copy in splitscreen.c.
#define FREE_VEHICLE_DATA_SIZE 0x740

// Pages of the selection screen: the common settings, then one per player.
#define FREE_PAGE_COMMON 0
#define FREE_PAGE_DUEL 1    // two players: how the duel is won
#define FREE_PAGE_PLAYER1 2 // vehicle and pilot; player 2 follows
// Value of sSelPlayers for one player per machine, over the internet.
#define FREE_SEL_ONLINE 3

// Online the room of the competition mode is used. Both choose their own vehicle
// and pilot, the host also island and what a crash does. The lobby words carry
// the agreement, with phases that the competition does not use:
//   PICK    choosing. Host: launchSeq = number of the flight it offers.
//   READY   guest only: ready for the flight with number launchSeq.
//   FLIGHT  flying flight number launchSeq. The host's words give the flight:
//           cls = island, test = what a crash does, menuAction = the guest's
//           pilot * 256 + vehicle, as the host starts it.
#define FREE_PHASE_PICK   16
#define FREE_PHASE_READY  17
#define FREE_PHASE_FLIGHT 18
// Frames the host keeps announcing the flight before it loads.
#define FREE_LAUNCH_FRAMES 24

enum FreeNote {
    FREE_NOTE_NONE,
    FREE_NOTE_LOST,
    FREE_NOTE_CHANGE
};

s32 gFreePlayActive = 0;
static s32 sReopen = 0;

static s32 sSelIsland = 0;
static s32 sSelPlayers = 1;
static s32 sSelVehicle[FREE_PLAYERS] = { 0, 2 };
static s32 sSelPilot[FREE_PLAYERS] = { 0, 2 };
static s32 sSelPage = FREE_PAGE_COMMON;
static s32 sSelRow = 0;
static s32 sSelDuelMode = FREE_DUEL_OFF;
static s32 sSelDuelGoal = 2; // index into sDuelGoals
static s32 sSelDuelTime = 2; // index into sDuelMinutes
static s32 sSelColl = SPLIT_COLLISION_OFF; // players touching each other: off, bounce, crash
static s32 sSelCrashContinue = 0; // 0: a hit restarts the flight
#define FREE_ROCKETS_ON 0
#define FREE_ROCKETS_ASSIST 1 // rockets that turn a little towards the other player
#define FREE_ROCKETS_OFF 2
static s32 sSelRockets = FREE_ROCKETS_ASSIST;

// Online selection and flight.
static s32 sOnline = 0;        // the running flight is shared over the internet
static s32 sLocal = 0;         // this machine's player: 0 host, 1 guest
static u32 sFreeSeq = 1;       // host: number of the next flight
static u32 sFreeSeen = 0;      // guest: number the host offers
static u32 sFlightId = 0;      // number of the running flight
static u32 sLeftFlight = 0;    // number of the flight that was just left
static s32 sReady = 0;         // guest: waits for the host's start
static s32 sLaunchFrames = -1; // host: counts while the start is announced
static s32 sRemoteFlying = 0;
static s32 sNote = FREE_NOTE_NONE;
static OnlineLobbyInfo sLobby; // what this machine sends during the flight
static u32 sRematchOwn = 0;    // number of the flight for which this machine wants a rematch
static u32 sRematchPeer = 0;   // and the other one
static OnlineLobbyInfo sHostStart; // the flight both machines load

// The running flight.
static s32 sPlayers = 1;
static u8 sPlayerVehicle[FREE_PLAYERS];
static u16 sPlayerPilot[FREE_PLAYERS];
// Flight test that gives each player's start pad.
static u8 sPlayerCls[FREE_PLAYERS];
static u8 sPlayerTest[FREE_PLAYERS];
static u8 sPlayerTaskVehicle[FREE_PLAYERS];
static TaskTPAD sStartPad[FREE_PLAYERS];

// Per player. After a landing, a crash or a dive into the water: seconds since
// the end of the flight, negative while flying.
static f32 sEndTime[FREE_PLAYERS] = { -1.0f, -1.0f };
static u8 sEndLanded[FREE_PLAYERS];
// Seconds since a hit that restarts the flight, negative without one.
static f32 sHitTime[FREE_PLAYERS] = { -1.0f, -1.0f };
// Flight time at which this player started.
static f32 sStartTime[FREE_PLAYERS];

// Two players: vehicle and camera as they were right after the start, so that
// one player can start again while the other one flies on.
static u8 sKeptVehicle[FREE_PLAYERS][FREE_VEHICLE_DATA_SIZE] __attribute__((aligned(16)));
static Camera sKeptCamera[FREE_PLAYERS] __attribute__((aligned(16)));

#define FREE_DUEL_GOALS 7
#define FREE_DUEL_TIMES 6
static const u8 sDuelGoals[FREE_DUEL_GOALS] = { 3, 5, 10, 15, 20, 30, 50 };
static const u8 sDuelMinutes[FREE_DUEL_TIMES] = { 1, 2, 3, 5, 10, 15 };

static const u16 sIslandMaps[FREE_ISLANDS] = {
    MAP_HOLIDAY_ISLAND, MAP_CRESCENT_ISLAND, MAP_LITTLE_STATES, MAP_EVER_FROST_ISLAND,
};
static const u8 sVehicles[FREE_VEHICLES] = {
    VEHICLE_HANG_GLIDER, VEHICLE_ROCKET_BELT, VEHICLE_GYROCOPTER,
    VEHICLE_SKY_DIVING,  VEHICLE_JUMBLE_HOPPER, VEHICLE_BIRDMAN,
};
// Whose flight test gives the start; another vehicle where the chosen one has
// no test on the island.
static u8 sTaskVehicle = VEHICLE_HANG_GLIDER;
static const u16 sPilots[FREE_PILOTS] = { PILOT_LARK, PILOT_KIWI, PILOT_GOOSE, PILOT_IBIS, PILOT_HAWK, PILOT_ROBIN };

static const char* freeText(const char* en, const char* de, const char* fr) {
    switch (splitUiLanguage()) {
    case UI_LANG_DE: return de;
    case UI_LANG_FR: return fr;
    default:         return en;
    }
}

static const char* freeIslandName(s32 island) {
    switch (island) {
    case 0:  return "Holiday Island";
    case 1:  return "Crescent Island";
    case 2:  return "Little States";
    default: return "Ever Frost Island";
    }
}

static const char* freeVehicleName(u8 veh) {
    switch (veh) {
    case VEHICLE_HANG_GLIDER: return "Hang Glider";
    case VEHICLE_ROCKET_BELT: return "Rocket Belt";
    case VEHICLE_SKY_DIVING:  return "Sky Diving";
    case VEHICLE_JUMBLE_HOPPER: return "Jumble Hopper";
    case VEHICLE_BIRDMAN:     return "Birdman";
    default:                  return "Gyrocopter";
    }
}

// Word copy (all sizes and addresses are multiples of 4). Volatile, so that the
// compiler does not turn it into a call to memcpy, which patches do not have.
static void freeCopy(void* dst, const void* src, u32 size) {
    volatile u32* to = (volatile u32*)dst;
    const u32* from = (const u32*)src;
    u32 i;

    for (i = 0; i < size / 4; i++) {
        to[i] = from[i];
    }
}

static void freeResetTimers(void) {
    s32 p;

    for (p = 0; p < FREE_PLAYERS; p++) {
        sEndTime[p] = -1.0f;
        sHitTime[p] = -1.0f;
        sStartTime[p] = 0.0f;
    }
}

s32 freeplayPlayers(void) {
    return sPlayers;
}

u16 freeplayPilot(s32 player) {
    return sPlayerPilot[player];
}

u8 freeplayVehicle(s32 player) {
    return sPlayerVehicle[player];
}

s32 freeplayFlying(s32 player) {
    if (sOnline && player != sLocal) {
        return sRemoteFlying;
    }
    return sEndTime[player] < 0.0f;
}

s32 freeplayInFlight(s32 player) {
    return sEndTime[player] < 0.0f && sHitTime[player] < 0.0f;
}

void freeplayShotDown(s32 player) {
    sHitTime[player] = 0.0f;
}

s32 freeplayCollisionMode(void) {
    return sSelColl;
}

s32 freeplayOnline(void) {
    return sOnline;
}

s32 freeplayLocalPlayer(void) {
    return sOnline ? sLocal : 0;
}

void freeplayRematchEvent(u32 flight) {
    if (flight == sFlightId) {
        sRematchPeer = flight;
    }
}

u32 freeplayFlightId(void) {
    return sFlightId;
}

void freeplaySetRemoteFlying(s32 flying) {
    sRemoteFlying = flying;
}

s32 freeplayCheckPeer(void) {
    OnlineLobbyInfo rem;
    u32 status = pw64_online_status();
    s32 got = pw64_online_sync_lobby(&sLobby, &rem);

    if ((status & 0xFu) == ONLINE_STATE_ERROR || ((status >> 24) & 1u) == 0) {
        return FREE_PEER_LOST;
    }
    // The host is back at the selection: its message about that got lost.
    if (got && sLocal == 1 && rem.phase == FREE_PHASE_PICK && rem.launchSeq > sFlightId) {
        return FREE_PEER_CHANGE;
    }
    return FREE_PEER_OK;
}

s32 freeplayOnTitleLoad(void) {
    s32 wasActive = gFreePlayActive;

    gFreePlayActive = 0;
    sOnline = 0;
    freeResetTimers();
    return wasActive;
}

s32 freeplayTakeReopen(void) {
    s32 reopen = sReopen;

    sReopen = 0;
    return reopen;
}

// The calmest flight test that takes place on this island with this vehicle and
// has a start pad: lowest class first.
static s32 freeFindTask(u16 map, u8 veh, u8* outCls, u8* outTest) {
    s32 cls;
    s32 test;

    for (cls = 0; cls < CLASS_COUNT; cls++) {
        for (test = 0; test < 4; test++) {
            u16 taskMap = 0;
            u16 terraId = 0;
            u16 envId = 0;
            TaskTPAD* tpad;

            if (taskInitTest(cls, veh, test, &taskMap, &terraId, &envId) == 0) {
                continue;
            }
            if (taskMap == map && taskGetTPAD(&tpad) > 0) {
                *outCls = (u8)cls;
                *outTest = (u8)test;
                return TRUE;
            }
        }
    }
    return FALSE;
}

// The flight test that gives this vehicle its start on the island.
static s32 freeResolveTask(u16 map, u8 veh, u8* outCls, u8* outTest, u8* outTaskVehicle) {
    *outTaskVehicle = veh;
    if (freeFindTask(map, veh, outCls, outTest)) {
        return TRUE;
    }
    // No sky diving on Little States, no jumble hopper on Ever-Frost.
    if (veh == VEHICLE_SKY_DIVING) {
        *outTaskVehicle = VEHICLE_HANG_GLIDER;
    } else if (veh == VEHICLE_JUMBLE_HOPPER) {
        *outTaskVehicle = VEHICLE_ROCKET_BELT; // starts standing on the ground
    } else {
        return FALSE;
    }
    return freeFindTask(map, *outTaskVehicle, outCls, outTest);
}

static s32 freeCanFly(s32 island, u8 veh) {
    u8 cls;
    u8 test;
    u8 taskVehicle;

    return freeResolveTask(sIslandMaps[island], veh, &cls, &test, &taskVehicle);
}

// Sets up the flight of one or two players; the title menu then loads it.
static s32 freeSetupFlight(s32 island, s32 players, const u8* veh, const u16* pilot) {
    Unk80362690_Unk0* slot = &D_80362690->unkC[0];
    s32 world = 0;
    s32 p;

    D_80362690->unk9C = 0;
    for (p = 0; p < players; p++) {
        sPlayerVehicle[p] = veh[p];
        sPlayerPilot[p] = pilot[p];
        if (!freeResolveTask(sIslandMaps[island], sPlayerVehicle[p], &sPlayerCls[p], &sPlayerTest[p],
                             &sPlayerTaskVehicle[p])) {
            return FALSE;
        }
    }
    sPlayers = players;
    // The island's weather, thermals and landing pads come from one flight
    // test: the first player's, except that a hang glider needs its thermals and
    // a sky diving test has little on the ground.
    if (sPlayers == 2 && sPlayerVehicle[0] != VEHICLE_HANG_GLIDER &&
        (sPlayerVehicle[1] == VEHICLE_HANG_GLIDER || sPlayerVehicle[0] == VEHICLE_SKY_DIVING)) {
        world = 1;
    }
    sTaskVehicle = sPlayerTaskVehicle[world];

    D_80362690->unkA2 = 0;
    D_80362690->unkA4 = FALSE;
    slot->pilot = sPlayerPilot[0];
    slot->veh = sPlayerVehicle[0];
    slot->cls = sPlayerCls[world];
    slot->test = sPlayerTest[world];
    gFreePlayActive = 1;
    sOnline = 0;
    // The title level is gone after this flight: have it loaded again.
    func_802EBBB8();
    return TRUE;
}

// The number that goes with the duel mode: hits or minutes.
static s32 freeDuelNumber(void) {
    return (sSelDuelMode == FREE_DUEL_TIME) ? sDuelMinutes[sSelDuelTime] : sDuelGoals[sSelDuelGoal];
}

// What the lobby carries in "test": bit 0 keeps flying after a crash, bits 4-5
// are the duel mode, bits 8-15 its number.
static u32 freeDuelPack(void) {
    u32 number = (sSelDuelMode == FREE_DUEL_OFF) ? 0 : (u32)freeDuelNumber();

    return (u32)sSelCrashContinue | ((u32)(sSelRockets == FREE_ROCKETS_OFF ? 1 : 0) << 1) |
           ((u32)(sSelRockets == FREE_ROCKETS_ASSIST ? 1 : 0) << 2) | ((u32)sSelDuelMode << 4) | (number << 8);
}

static void freeDuelUnpack(u32 packed) {
    s32 mode = (s32)((packed >> 4) & 3u);
    s32 number = (s32)((packed >> 8) & 0xFFu);
    s32 rocketsOff = (s32)((packed >> 1) & 1u);

    freeRocketsEnable(!rocketsOff);
    freeRocketsAssist(!rocketsOff && ((packed >> 2) & 1u) != 0);
    if ((mode != FREE_DUEL_POINTS && mode != FREE_DUEL_TIME) || rocketsOff) {
        mode = FREE_DUEL_OFF;
    }
    freeDuelConfigure(mode, (mode == FREE_DUEL_TIME) ? number * 60 : number);
}

// One or two players on this machine.
static s32 freeStartFlight(void) {
    u8 veh[FREE_PLAYERS];
    u16 pilot[FREE_PLAYERS];
    s32 p;

    for (p = 0; p < FREE_PLAYERS; p++) {
        veh[p] = sVehicles[sSelVehicle[p]];
        pilot[p] = sPilots[sSelPilot[p]];
    }
    if (!freeSetupFlight(sSelIsland, sSelPlayers, veh, pilot)) {
        return FALSE;
    }
    pw64_set_split_enabled(sPlayers == 2);
    // One player flies without rockets and crosshair (bit 1 = rockets off).
    freeDuelUnpack((sPlayers == 2) ? freeDuelPack() : 2u);
    return TRUE;
}

static s32 freeKnownVehicle(u32 veh) {
    s32 i;

    for (i = 0; i < FREE_VEHICLES; i++) {
        if (sVehicles[i] == veh) {
            return TRUE;
        }
    }
    return FALSE;
}

// Both machines load the flight that sHostStart describes.
static s32 freeStartOnline(void) {
    u32 guestVeh = sHostStart.menuAction & 0xFFu;
    u32 guestPilot = (sHostStart.menuAction >> 8) & 0xFFu;
    u8 veh[FREE_PLAYERS];
    u16 pilot[FREE_PLAYERS];

    if (sHostStart.cls >= FREE_ISLANDS || !freeKnownVehicle(sHostStart.veh) || !freeKnownVehicle(guestVeh) ||
        sHostStart.pilot >= FREE_PILOTS || guestPilot >= FREE_PILOTS) {
        return FALSE;
    }
    veh[0] = (u8)sHostStart.veh;
    veh[1] = (u8)guestVeh;
    pilot[0] = (u16)sHostStart.pilot;
    pilot[1] = (u16)guestPilot;
    if (!freeSetupFlight((s32)sHostStart.cls, FREE_PLAYERS, veh, pilot)) {
        return FALSE;
    }
    sOnline = 1;
    sLocal = (pw64_online_mode() == ONLINE_ROLE_GUEST) ? 1 : 0;
    sFlightId = sHostStart.launchSeq;
    sLeftFlight = 0;
    sRemoteFlying = 0;
    sRematchOwn = 0;
    sRematchPeer = 0;
    sSelIsland = (s32)sHostStart.cls;
    sSelCrashContinue = (sHostStart.test & 1u) != 0;
    sSelRockets = (sHostStart.test & 2u) ? FREE_ROCKETS_OFF
                                         : (((sHostStart.test & 4u) != 0) ? FREE_ROCKETS_ASSIST : FREE_ROCKETS_ON);
    freeDuelUnpack(sHostStart.test);
    pw64_set_split_enabled(0);
    splitSetOnlineCollisionMode((s32)sHostStart.collMode);

    sLobby = sHostStart;
    sLobby.pilot = pilot[sLocal];
    sLobby.veh = veh[sLocal];
    return TRUE;
}

static void freeBeginBoxes(void) {
    func_80314154();
    uvGfxSetFlags(GFX_STATE_XLU);
    uvGfxClearFlags(GFX_STATE_AA | GFX_STATE_ZBUFFER);
    uvGfxBindTexture(GFX_STATE_TEXTURE_NONE);
}

// Rows of the selection screen, from the top.
#define FREE_ROW_Y(row) (160 - (row) * 40)
#define FREE_ROW_HEIGHT 37

static s32 freePageRows(void) {
    if (sSelPage == FREE_PAGE_COMMON) {
        return (sSelPlayers == 1) ? 3 : 4; // no rockets for one player
    }
    return (sSelPage == FREE_PAGE_DUEL) ? 3 : 2;
}

static s32 freeSelOnline(void) {
    return sSelPlayers == FREE_SEL_ONLINE;
}

static s32 freeLastPage(void) {
    return freeSelOnline() ? FREE_PAGE_PLAYER1 : FREE_PAGE_PLAYER1 + sSelPlayers - 1;
}

// The duel page is for the one who decides: not for a guest, not for one player.
static s32 freeHasDuelPage(s32 role) {
    return role != ONLINE_ROLE_GUEST && (sSelPlayers == 2 || freeSelOnline());
}

static s32 freeNextPage(s32 role) {
    if (sSelPage == FREE_PAGE_COMMON) {
        return freeHasDuelPage(role) ? FREE_PAGE_DUEL : FREE_PAGE_PLAYER1;
    }
    if (sSelPage == FREE_PAGE_DUEL) {
        return FREE_PAGE_PLAYER1;
    }
    return sSelPage + 1;
}

static s32 freePrevPage(s32 role) {
    if (sSelPage == FREE_PAGE_PLAYER1) {
        return freeHasDuelPage(role) ? FREE_PAGE_DUEL : FREE_PAGE_COMMON;
    }
    if (sSelPage == FREE_PAGE_DUEL) {
        return FREE_PAGE_COMMON;
    }
    return sSelPage - 1;
}

// Whose vehicle and pilot the current page shows. Online it is always the first
// entry: this machine's own choice.
static s32 freePagePlayer(void) {
    return freeSelOnline() ? 0 : ((sSelPage > FREE_PAGE_PLAYER1) ? sSelPage - FREE_PAGE_PLAYER1 : 0);
}

// What this frame's exchange with the other machine showed.
typedef struct {
    s32 role;  // ONLINE_ROLE_*
    s32 peer;  // 1: the other machine's lobby words are there
    u32 status;
    OnlineLobbyInfo rem;
} FreeLink;

static void freeSelectLink(FreeLink* link) {
    OnlineLobbyInfo loc;

    link->role = freeSelOnline() ? pw64_online_mode() : ONLINE_ROLE_OFFLINE;
    link->peer = 0;
    link->status = 0;
    if (link->role == ONLINE_ROLE_OFFLINE) {
        return;
    }
    link->status = pw64_online_status();
    if ((link->status & 0xFu) == ONLINE_STATE_ERROR) {
        pw64_online_disconnect();
        link->role = ONLINE_ROLE_OFFLINE;
        sNote = FREE_NOTE_LOST;
        sSelPage = FREE_PAGE_COMMON;
        sSelRow = 0;
        sReady = 0;
        sLaunchFrames = -1;
        return;
    }
    if (sLaunchFrames >= 0) {
        loc = sHostStart;
    } else {
        uvMemSet(&loc, 0, sizeof(loc));
        if (link->role == ONLINE_ROLE_HOST) {
            loc.phase = FREE_PHASE_PICK;
            loc.launchSeq = sFreeSeq;
        } else {
            loc.phase = sReady ? FREE_PHASE_READY : FREE_PHASE_PICK;
            loc.launchSeq = sReady ? sFreeSeen : 0;
        }
        loc.pilot = sPilots[sSelPilot[0]];
        loc.veh = sVehicles[sSelVehicle[0]];
        loc.cls = sSelIsland;
        loc.test = freeDuelPack();
        loc.collMode = (u32)sSelColl;
    }
    if (pw64_online_sync_lobby(&loc, &link->rem) && ((link->status >> 24) & 1u)) {
        link->peer = 1;
    }
    if (link->peer && link->role == ONLINE_ROLE_GUEST && link->rem.phase == FREE_PHASE_PICK) {
        sFreeSeen = link->rem.launchSeq;
    }
}

static s32 freeGuestReady(const FreeLink* link) {
    return link->peer && link->rem.phase == FREE_PHASE_READY && link->rem.launchSeq == sFreeSeq &&
           freeKnownVehicle(link->rem.veh) && link->rem.pilot < FREE_PILOTS;
}

// The host's start: remember the flight and announce it for a moment.
static s32 freeHostLaunch(const FreeLink* link) {
    u8 own = sVehicles[sSelVehicle[0]];

    if (!freeCanFly(sSelIsland, own) || !freeCanFly(sSelIsland, (u8)link->rem.veh)) {
        return FALSE;
    }
    uvMemSet(&sHostStart, 0, sizeof(sHostStart));
    sHostStart.phase = FREE_PHASE_FLIGHT;
    sHostStart.launchSeq = sFreeSeq++;
    sHostStart.pilot = sPilots[sSelPilot[0]];
    sHostStart.veh = own;
    sHostStart.cls = sSelIsland;
    sHostStart.test = freeDuelPack();
    sHostStart.collMode = (u32)sSelColl;
    sHostStart.menuAction = (link->rem.pilot << 8) | link->rem.veh;
    sLaunchFrames = 0;
    return TRUE;
}

// The host's duel, for the guest who cannot change it.
static void freeDrawDuelLine(u32 packed) {
    u32 mode = (packed >> 4) & 3u;
    u32 number = (packed >> 8) & 0xFFu;
    char line[40];

    if (mode == FREE_DUEL_POINTS) {
        uvSprintf(line, "%s %d %s", freeText("Duel:", "Duell:", "Duel:"), (s32)number,
                  freeText("hits", "Treffer", "touches"));
    } else if (mode == FREE_DUEL_TIME) {
        uvSprintf(line, "%s %d min", freeText("Duel:", "Duell:", "Duel:"), (s32)number);
    } else {
        return;
    }
    splitPrintBoldCentered(160, 68, line, 0xFF, 0xFF, 0xFF, 0xFF);
}

// The lines under the rows: who is there and what the other one does.
static void freeDrawOnlineStatus(const FreeLink* link) {
    char line[48];
    char code[8];
    const char* state = NULL;
    u8 r = 0xFF;
    u8 g = 0xE6;
    u8 b = 0x50;

    if (sNote != FREE_NOTE_NONE) {
        const char* note = (sNote == FREE_NOTE_LOST)
                               ? freeText("Connection lost", "Verbindung getrennt", "Connexion perdue")
                               : freeText("The other player changes", "Mitspieler waehlt neu", "L'autre joueur change");

        splitPrintBoldCentered(160, (sSelPage == FREE_PAGE_COMMON || sSelPage == FREE_PAGE_DUEL) ? 58 : 92, note, 0xFF, 0x80, 0x60, 0xFF);
    }
    if (link->role == ONLINE_ROLE_OFFLINE) {
        return;
    }
    if (!link->peer) {
        pw64_online_get_code(code);
        uvSprintf(line, "Code %s", code);
        if (sSelPage != FREE_PAGE_COMMON && sSelPage != FREE_PAGE_DUEL) {
            splitPrintBoldCentered(160, 68, line, 0xFF, 0xFF, 0xFF, 0xFF);
        }
        state = freeText("Waiting for the other player", "Warte auf Mitspieler", "En attente de l'autre joueur");
    } else if (link->rem.phase < FREE_PHASE_PICK) {
        state = freeText("Other player is in competition", "Mitspieler ist im Wettkampf", "L'autre joueur est en course");
        r = 0xFF, g = 0x55, b = 0x55;
    } else if (link->role == ONLINE_ROLE_HOST) {
        if (sLaunchFrames >= 0) {
            state = freeText("Starting", "Start", "Depart");
        } else if (freeGuestReady(link)) {
            state = freeText("Other player is ready", "Mitspieler ist bereit", "L'autre joueur est pret");
            r = 0x70, g = 0xFF, b = 0x90;
        } else if (link->rem.phase == FREE_PHASE_FLIGHT) {
            state = freeText("Other player is still flying", "Mitspieler fliegt noch", "L'autre joueur vole encore");
        } else {
            state = freeText("Other player is choosing", "Mitspieler waehlt noch", "L'autre joueur choisit");
        }
    } else {
        if (sSelPage != FREE_PAGE_COMMON && sNote == FREE_NOTE_NONE && link->rem.cls < FREE_ISLANDS) {
            splitPrintBoldCentered(160, 92, freeIslandName((s32)link->rem.cls), 0xFF, 0x80, 0xFF, 0xFF);
            freeDrawDuelLine(link->rem.test);
        }
        if (link->rem.phase == FREE_PHASE_FLIGHT) {
            state = freeText("Host is still flying", "Gastgeber fliegt noch", "L'hote vole encore");
        } else if (sReady) {
            state = freeText("Ready. Waiting for host", "Bereit. Warte auf Gastgeber", "Pret. Attente de l'hote");
            r = 0x70, g = 0xFF, b = 0x90;
        } else {
            state = freeText("Host is choosing", "Gastgeber waehlt", "L'hote choisit");
        }
    }
    splitPrintBoldCentered(160, (sSelPage == FREE_PAGE_COMMON || sSelPage == FREE_PAGE_DUEL) ? 42 : 44, state, r, g, b, 0xFF);
}

static const char* freeKeys(const FreeLink* link) {
    if (sSelPage == FREE_PAGE_COMMON) {
        if (link->role != ONLINE_ROLE_OFFLINE) {
            return freeText("A Next   B Disconnect", "A Weiter   B Trennen", "A Suite   B Couper");
        }
        return freeText("A Next   B Back", "A Weiter   B Titel", "A Suite   B Retour");
    }
    if (link->role == ONLINE_ROLE_GUEST) {
        if (sReady) {
            return freeText("B Not ready", "B Nicht bereit", "B Pas pret");
        }
        return freeText("A Ready   B Disconnect", "A Bereit   B Trennen", "A Pret   B Couper");
    }
    if (sSelPage < freeLastPage()) {
        return freeText("A Next   B Back", "A Weiter   B Zurueck", "A Suite   B Retour");
    }
    return freeText("A Start   B Back", "A Start   B Zurueck", "A Depart   B Retour");
}

static void freeDrawSelectScreen(const FreeLink* link, s32 failed) {
    Camera* camera = D_80362690->unkC[D_80362690->unk9C].unk70;
    const char* values[FREE_MAX_ROWS];
    const char* labels[FREE_MAX_ROWS];
    const char* title = freeText("FREE PLAY", "FREIES SPIEL", "VOL LIBRE");
    s32 player = freePagePlayer();
    s32 rows = freePageRows();
    u8 tr = 0x00;
    u8 tg = 0xFF;
    s32 row;

    if (sSelPage == FREE_PAGE_COMMON) {
        labels[0] = freeText("Island", "Insel", "Ile");
        labels[1] = freeText("Players", "Spieler", "Joueurs");
        labels[2] = freeText("On crash", "Bei Absturz", "En cas de choc");
        labels[3] = freeText("Rockets", "Raketen", "Roquettes");
        values[3] = (sSelRockets == FREE_ROCKETS_OFF)
                        ? freeText("Off", "Aus", "Non")
                        : ((sSelRockets == FREE_ROCKETS_ASSIST) ? freeText("Aim assist", "Zielhilfe", "Aide a la visee")
                                                                 : freeText("On", "An", "Oui"));
        values[0] = freeIslandName(sSelIsland);
        values[1] = freeSelOnline() ? "Online" : ((sSelPlayers == 2) ? "2" : "1");
        values[2] = sSelCrashContinue ? freeText("Fly on", "Weiterfliegen", "Continuer")
                                      : freeText("Restart", "Neustart", "Recommencer");
    } else if (sSelPage == FREE_PAGE_DUEL) {
        static char sDuelText[24];
        const char* unit = freeText("hits", "Treffer", "touches");

        title = freeText("DUEL", "DUELL", "DUEL");
        labels[0] = freeText("Mode", "Modus", "Mode");
        labels[1] = freeText("Goal", "Ziel", "But");
        labels[2] = freeText("Collisions", "Zusammenstoesse", "Collisions");
        values[2] = (sSelColl == SPLIT_COLLISION_BOUNCE)
                        ? freeText("Bounce", "Abprallen", "Rebond")
                        : ((sSelColl == SPLIT_COLLISION_CRASH) ? freeText("Crash", "Absturz", "Crash")
                                                                : freeText("Off", "Aus", "Non"));
        if (sSelDuelMode == FREE_DUEL_POINTS) {
            values[0] = freeText("First to", "Punkteziel", "Premier a");
            uvSprintf(sDuelText, "%d %s", freeDuelNumber(), unit);
        } else if (sSelDuelMode == FREE_DUEL_TIME) {
            values[0] = freeText("Most hits in", "Meiste in", "Le plus en");
            uvSprintf(sDuelText, "%d min", freeDuelNumber());
        } else {
            values[0] = freeText("Off", "Aus", "Non");
            uvSprintf(sDuelText, "-");
        }
        values[1] = sDuelText;
    } else {
        labels[0] = freeText("Vehicle", "Fahrzeug", "Engin");
        labels[1] = freeText("Pilot", "Pilot", "Pilote");
        values[0] = freeVehicleName(sVehicles[sSelVehicle[player]]);
        values[1] = splitPilotName(sPilots[sSelPilot[player]]);
        if (freeSelOnline()) {
            s32 host = (link->role != ONLINE_ROLE_GUEST);

            title = host ? freeText("ONLINE HOST", "ONLINE GASTGEBER", "EN LIGNE HOTE")
                         : freeText("ONLINE GUEST", "ONLINE GAST", "EN LIGNE INVITE");
            tr = host ? 0xFF : 0x00;
            tg = host ? 0x55 : 0xFF;
        } else if (sSelPlayers == 2) {
            title = (player == 0) ? freeText("PLAYER 1", "SPIELER 1", "JOUEUR 1")
                                  : freeText("PLAYER 2", "SPIELER 2", "JOUEUR 2");
            tr = (player == 0) ? 0xFF : 0x00;
            tg = (player == 0) ? 0x55 : 0xFF;
        }
    }

    uvGfxBegin();
    uvChan_80204FC4(camera->unk22C);
    splitSetHudScissor(-1);

    freeBeginBoxes();
    splitDrawBoxFill(0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, 0x00, 0x06, 0x12, 0x9C);
    splitDrawBoxFill(18, 201, 302, 228, 0x0C, 0x16, 0x2E, 0xE2);
    splitDrawBoxBorder(18, 201, 302, 228, 2, tr, tg, 0xFF, 0xFF);
    for (row = 0; row < rows; row++) {
        s32 y0 = FREE_ROW_Y(row);
        s32 y1 = y0 + FREE_ROW_HEIGHT;

        if (row == sSelRow) {
            splitDrawBoxFill(30, y0, 290, y1, 0x24, 0x34, 0x5C, 0xEC);
            splitDrawBoxBorder(30, y0, 290, y1, 2, 0xFF, 0xE6, 0x40, 0xFF);
        } else {
            splitDrawBoxFill(30, y0, 290, y1, 0x0C, 0x12, 0x24, 0xDC);
            splitDrawBoxBorder(30, y0, 290, y1, 1, 0x48, 0x70, 0xA8, 0xFF);
        }
    }
    splitDrawBoxFill(18, 12, 302, 36, 0x08, 0x0C, 0x18, 0xD8);
    func_803141E4();

    splitPrintBoldCentered(160, 205, title, tr, tg, 0xFF, 0xFF);
    for (row = 0; row < rows; row++) {
        s32 y0 = FREE_ROW_Y(row);

        splitPrintBoldCentered(160, y0 + 19, labels[row], 0x98, 0xB0, 0xCC, 0xFF);
        splitPrintBoldCentered(160, y0 + 2, values[row], 0xFF, (row == sSelRow) ? 0xE6 : 0xFF,
                               (row == sSelRow) ? 0x50 : 0xFF, 0xFF);
    }
    freeDrawOnlineStatus(link);
    if (failed) {
        splitPrintBoldCentered(160, 15, freeText("Not available", "Nicht verfuegbar", "Indisponible"), 0xFF, 0x55,
                               0x55, 0xFF);
    } else {
        splitPrintBoldCentered(160, 15, freeKeys(link), 0xFF, 0xE6, 0x50, 0xFF);
    }
    uvFontGenDlist();
    uvGfxEnd();
}

static void freeChangeValue(s32 step) {
    s32 player = freePagePlayer();

    if (sSelPage == FREE_PAGE_COMMON) {
        if (sSelRow == 0) {
            sSelIsland = (sSelIsland + step + FREE_ISLANDS) % FREE_ISLANDS;
        } else if (sSelRow == 1) {
            sSelPlayers = ((sSelPlayers - 1 + step + FREE_SEL_ONLINE) % FREE_SEL_ONLINE) + 1;
        } else if (sSelRow == 2) {
            sSelCrashContinue ^= 1;
        } else {
            sSelRockets = (sSelRockets + step + 3) % 3;
        }
    } else if (sSelPage == FREE_PAGE_DUEL) {
        if (sSelRow == 0) {
            sSelDuelMode = (sSelDuelMode + step + 3) % 3;
        } else if (sSelRow == 2) {
            sSelColl = (sSelColl + step + 3) % 3;
        } else if (sSelDuelMode == FREE_DUEL_POINTS) {
            sSelDuelGoal = (sSelDuelGoal + step + FREE_DUEL_GOALS) % FREE_DUEL_GOALS;
        } else if (sSelDuelMode == FREE_DUEL_TIME) {
            sSelDuelTime = (sSelDuelTime + step + FREE_DUEL_TIMES) % FREE_DUEL_TIMES;
        }
        sReady = 0;
    } else if (sSelRow == 0) {
        sSelVehicle[player] = (sSelVehicle[player] + step + FREE_VEHICLES) % FREE_VEHICLES;
        sReady = 0;
    } else {
        sSelPilot[player] = (sSelPilot[player] + step + FREE_PILOTS) % FREE_PILOTS;
        sReady = 0;
    }
}

// A on the last page, or on the way there. Returns TRUE when a flight on this
// machine has been set up.
static s32 freeConfirm(const FreeLink* link, s32* failed) {
    if (freeSelOnline()) {
        if (link->role == ONLINE_ROLE_OFFLINE) {
            sndPlaySfx(SFX_UI_CONFIRM);
            s32 joined = splitRunOnlineLobbyScreen();

            if (joined != ONLINE_ROLE_OFFLINE) {
                sSelPage = (joined == ONLINE_ROLE_GUEST) ? FREE_PAGE_PLAYER1 : FREE_PAGE_DUEL;
                sSelRow = 0;
                sReady = 0;
                sFreeSeen = 0;
                sLeftFlight = 0;
            }
        } else if (sSelPage == FREE_PAGE_COMMON || sSelPage == FREE_PAGE_DUEL) {
            sndPlaySfx(SFX_UI_CONFIRM);
            sSelPage = freeNextPage(link->role);
            sSelRow = 0;
        } else if (link->role == ONLINE_ROLE_GUEST) {
            sndPlaySfx(SFX_UI_CONFIRM);
            sReady = 1;
        } else if (freeGuestReady(link)) {
            sndPlaySfx(SFX_UI_CONFIRM);
            if (!freeHostLaunch(link)) {
                *failed = 1;
            }
        } else {
            sndPlaySfx(SFX_UI_CANCEL);
        }
        return FALSE;
    }
    sndPlaySfx(SFX_UI_CONFIRM);
    if (sSelPage < freeLastPage()) {
        sSelPage = freeNextPage(link->role);
        sSelRow = 0;
        return FALSE;
    }
    if (freeStartFlight()) {
        return TRUE;
    }
    *failed = 1;
    return FALSE;
}

// B. Returns TRUE to leave for the title menu.
static s32 freeBack(const FreeLink* link) {
    sndPlaySfx(SFX_UI_CANCEL);
    if (link->role == ONLINE_ROLE_GUEST) {
        if (sReady) {
            sReady = 0;
            return FALSE;
        }
        pw64_online_disconnect();
        sSelPage = FREE_PAGE_COMMON;
    } else if (sSelPage != FREE_PAGE_COMMON) {
        sSelPage = freePrevPage(link->role);
    } else if (link->role == ONLINE_ROLE_HOST) {
        pw64_online_disconnect();
    } else {
        return TRUE;
    }
    sSelRow = 0;
    return FALSE;
}

s32 freeplayRunSelectScreen(void) {
    s32 stickLock = 1;
    s32 failed = 0;
    s32 frame = 0;
    FreeLink link;

    sSelPage = FREE_PAGE_COMMON;
    sSelRow = 0;
    sReady = 0;
    sFreeSeen = 0;
    sLaunchFrames = -1;
    if (pw64_online_mode() != ONLINE_ROLE_OFFLINE) {
        sSelPlayers = FREE_SEL_ONLINE;
        // The guest has nothing to set on the first page.
        if (pw64_online_mode() == ONLINE_ROLE_GUEST) {
            sSelPage = FREE_PAGE_PLAYER1;
        }
    }
    while (TRUE) {
        f32 sx;
        f32 sy;
        s32 press;
        s32 step = 0;

        demo_80323020();
        func_80313D74();
        if (D_80378CE0 != NULL) {
            func_80343B5C();
        }

        sx = gControllerInfo[0].stickAxes[0];
        sy = gControllerInfo[0].stickAxes[1];
        press = (gControllerInfo[0].button & ~gControllerInfo[0].prevButton);
        if (sx > -0.35f && sx < 0.35f && sy > -0.35f && sy < 0.35f) {
            stickLock = 0;
        }

        freeSelectLink(&link);
        frame++;
        if (link.peer) {
            // The other machine still flies the flight that was left here.
            if (sLeftFlight != 0 && link.rem.phase == FREE_PHASE_FLIGHT && link.rem.launchSeq == sLeftFlight &&
                (frame % 30) == 0) {
                pw64_online_send_event(ONLINE_EVENT_FREE_SELECT, sLeftFlight, 0);
            }
            if (link.role == ONLINE_ROLE_GUEST && sReady && sFreeSeen != 0 &&
                link.rem.phase == FREE_PHASE_FLIGHT && link.rem.launchSeq == sFreeSeen) {
                sHostStart = link.rem;
                if (freeStartOnline()) {
                    pw64_online_sync_lobby(&sLobby, &link.rem);
                    sndPlaySfx(SFX_UI_TEST_START);
                    return TRUE;
                }
                sReady = 0;
                failed = 1;
            }
        }
        if (sLaunchFrames >= 0) {
            if (++sLaunchFrames >= FREE_LAUNCH_FRAMES) {
                sLaunchFrames = -1;
                if (freeStartOnline()) {
                    return TRUE;
                }
                failed = 1;
            }
            freeDrawSelectScreen(&link, failed);
            continue;
        }
        if (press != 0) {
            sNote = FREE_NOTE_NONE;
        }

        // The D-pad may be bound to the stick as well: one press is one step.
        if ((press & U_JPAD) || (sy > 0.55f && !stickLock)) {
            sSelRow = (sSelRow + freePageRows() - 1) % freePageRows();
            stickLock = 1;
            sndPlaySfx(SFX_UI_MOVE_CHIME);
        } else if ((press & D_JPAD) || (sy < -0.55f && !stickLock)) {
            sSelRow = (sSelRow + 1) % freePageRows();
            stickLock = 1;
            sndPlaySfx(SFX_UI_MOVE_CHIME);
        } else if ((press & R_JPAD) || (sx > 0.55f && !stickLock)) {
            step = 1;
            stickLock = 1;
        } else if ((press & L_JPAD) || (sx < -0.55f && !stickLock)) {
            step = -1;
            stickLock = 1;
        } else if (press & (A_BUTTON | START_BUTTON)) {
            if (freeConfirm(&link, &failed)) {
                return TRUE;
            }
            stickLock = 1;
            // The connection may just have been made.
            freeSelectLink(&link);
        } else if (press & B_BUTTON) {
            failed = 0;
            if (freeBack(&link)) {
                return FALSE;
            }
            freeSelectLink(&link);
        }

        if (step != 0) {
            failed = 0;
            // While a room is open the number of players stays.
            if (sSelPage == FREE_PAGE_COMMON && sSelRow == 1 && link.role != ONLINE_ROLE_OFFLINE) {
                sndPlaySfx(SFX_UI_CANCEL);
            } else {
                sndPlaySfx(SFX_UI_MOVE_CHIME);
                freeChangeValue(step);
            }
        }

        freeDrawSelectScreen(&link, failed);
    }
}

// The start pad of one player, read from the flight test that gives it.
static void freeReadStartPad(s32 player) {
    u16 map;
    u16 terraId;
    u16 envId;
    TaskTPAD* tpad;
    TaskLPAD* lpad;

    taskInitTest(sPlayerCls[player], sPlayerTaskVehicle[player], sPlayerTest[player], &map, &terraId, &envId);
    if (taskGetTPAD(&tpad) <= 0) {
        return;
    }
    freeCopy(&sStartPad[player], &tpad[0], sizeof(TaskTPAD));
    // A hang glider start lies far from its landing pad: jump out above the pad.
    if (sPlayerVehicle[player] == VEHICLE_SKY_DIVING && sPlayerTaskVehicle[player] != VEHICLE_SKY_DIVING &&
        taskGetLPAD(&lpad) > 0) {
        sStartPad[player].pos.x = lpad[0].pos.x;
        sStartPad[player].pos.y = lpad[0].pos.y;
    }
}

static void freeUseStartPad(s32 player) {
    TaskTPAD* tpad;

    if (taskGetTPAD(&tpad) > 0) {
        freeCopy(&tpad[0], &sStartPad[player], sizeof(TaskTPAD));
    }
}

// The task stays for its start pad, landing pads, wind, thermals and weather.
// Rings, balls, targets and the like are loaded as empty lists, which also
// resets what an earlier flight test left behind.
void freeplayInitTask(Unk80362690* arg0, Unk80362690_Unk0* slot) {
    TaskObjects* task;
    s32 p;

    for (p = 0; p < sPlayers; p++) {
        freeReadStartPad(p);
    }
    taskInitTest(slot->cls, sTaskVehicle, slot->test, &arg0->map, &arg0->terraId, &arg0->envId);
    freeUseStartPad(0);

    task = (TaskObjects*)((u8*)taskGet_80345C80() - __builtin_offsetof(TaskObjects, comm.unk48));
    task->comm.countRNGS = 0;
    task->comm.countBALS = 0;
    task->comm.countTARG = 0;
    task->comm.countHPAD = 0;
    task->comm.countBTGT = 0;
    task->comm.countPHTS = 0;
    task->comm.countFALC = 0;
    task->comm.countHOPD = 0;
}

void freeplayAfterTaskLoad(Unk80362690* arg0) {
    // Hidden bonus stars would swap the vehicle: take them out of the world.
    bonusDeinit();
    // The state of a finished task: no goals, no "land now", no time limit.
    arg0->unkA0 = 0;
    freeResetTimers();
    freeRocketsReset();
}

void freeplayPlayerSetup(Unk80362690_Unk0* slot, s32 player) {
    slot->veh = sPlayerVehicle[player];
    slot->pilot = sPlayerPilot[player];
    freeUseStartPad(player);
}

// Free flight has no limit on photos: the game counts the pictures taken, and
// counting from zero again every frame leaves it with all of its film.
extern s32 D_8035052C;

void freeplayRefillFilm(void) {
    D_8035052C = 0;
}

s32 freeplayStartsClose(void) {
    f32 dx = sStartPad[1].pos.x - sStartPad[0].pos.x;
    f32 dy = sStartPad[1].pos.y - sStartPad[0].pos.y;
    f32 dz = sStartPad[1].pos.z - sStartPad[0].pos.z;

    return (dx * dx) + (dy * dy) + (dz * dz) < (8.0f * 8.0f);
}

void freeplaySplitReady(Unk80362690* arg0) {
    s32 p;

    // Sky divers skip the formation. Done before the contexts are kept, because
    // it loads the world below, which happens only once.
    for (p = 0; p < FREE_PLAYERS; p++) {
        Unk80362690_Unk0* slot;

        pw64_player_switch(p);
        slot = &arg0->unkC[0];
        if (slot->veh == VEHICLE_SKY_DIVING) {
            D_80367700 = (SkyDivingData*)slot->vehicleData;
            skydivingBelow(D_80367700);
        }
    }
    for (p = 0; p < FREE_PLAYERS; p++) {
        Unk80362690_Unk0* slot;

        pw64_player_switch(p);
        slot = &arg0->unkC[0];
        freeCopy(sKeptVehicle[p], slot->vehicleData, FREE_VEHICLE_DATA_SIZE);
        freeCopy(&sKeptCamera[p], slot->unk70, sizeof(Camera));
        pw64_player_keep(p);
    }
    pw64_player_switch(freeplayLocalPlayer());
}

static void freeDropSmoke(s16* smokeId, s16 none) {
    if (*smokeId >= 0 && *smokeId != 0xFF) {
        smokeDelete(*smokeId);
    }
    *smokeId = none;
}

// The models a vehicle starts with (a crash or a parachute swaps them).
static void freeResetModel(Unk80362690_Unk0* slot) {
    switch (slot->veh) {
    case VEHICLE_HANG_GLIDER: {
        HangGliderData* hg = (HangGliderData*)slot->vehicleData;

        uvDobjModel(hg->objId, hg->modelId);
        uvDobjState(hg->objId, hg->unk2);
        func_802CAA90(hg->objId);
        break;
    }
    case VEHICLE_ROCKET_BELT: {
        RocketBeltData* rb = (RocketBeltData*)slot->vehicleData;

        uvDobjModel(rb->objId, rb->modelId);
        uvDobjState(rb->objId, rb->unk2);
        break;
    }
    case VEHICLE_SKY_DIVING: {
        SkyDivingData* sd = (SkyDivingData*)slot->vehicleData;

        uvDobjModel(sd->objId, sd->unk1C0);
        uvDobjState(sd->objId, sd->unk2);
        break;
    }
    case VEHICLE_JUMBLE_HOPPER: {
        JumbleHopperData* jh = (JumbleHopperData*)slot->vehicleData;

        uvDobjModel(jh->objId, jh->modelId);
        uvDobjState(jh->objId, jh->unk2);
        break;
    }
    case VEHICLE_BIRDMAN: {
        BirdmanData* bm = (BirdmanData*)slot->vehicleData;

        uvDobjModel(bm->objId, bm->unk3F4);
        uvDobjState(bm->objId, bm->unk2);
        break;
    }
    }
}

void freeplayPlayerRestart(Unk80362690* arg0, s32 player) {
    Unk80362690_Unk0* slot;

    pw64_player_switch(player);
    slot = &arg0->unkC[0];

    // End what the flight left in the world before its handles are forgotten.
    freeRocketsDrop(slot, player);
    freeDropSmoke(&slot->smokeId, -1);
    switch (slot->veh) {
    case VEHICLE_HANG_GLIDER:
        D_803676F0 = (HangGliderData*)slot->vehicleData;
        hangGliderEnterLeave(D_803676F0);
        break;
    case VEHICLE_GYROCOPTER:
        D_803676F4 = (GyrocopterData*)slot->vehicleData;
        freeDropSmoke(&D_803676F4->unk94, 0xFF);
        freeDropSmoke(&D_803676F4->unk96, 0xFF);
        freeDropSmoke(&D_803676F4->unk98, 0xFF);
        freeDropSmoke(&D_803676F4->unk9A, 0xFF);
        gyrocopterEnterLeave(D_803676F4);
        break;
    case VEHICLE_ROCKET_BELT:
        D_803676F8 = (RocketBeltData*)slot->vehicleData;
        rocketBeltEnterLeave(D_803676F8);
        break;
    case VEHICLE_JUMBLE_HOPPER:
        D_80367708 = (JumbleHopperData*)slot->vehicleData;
        jumbleHopperEnterLeave(D_80367708);
        break;
    case VEHICLE_BIRDMAN:
        D_80367704 = (BirdmanData*)slot->vehicleData;
        birdEnterLeave(D_80367704);
        break;
    // Not for the sky diver: it would unload the landing pads for both players.
    }

    freeCopy(slot->vehicleData, sKeptVehicle[player], FREE_VEHICLE_DATA_SIZE);
    freeCopy(slot->unk70, &sKeptCamera[player], sizeof(Camera));
    pw64_player_reset(player);
    slot = &arg0->unkC[0];
    func_8032B508(slot->unk74);
    freeResetModel(slot);

    sEndTime[player] = -1.0f;
    sHitTime[player] = -1.0f;
    sStartTime[player] = D_8034F850;
}

static s32 freeRestart(Unk80362690* arg0) {
    freeRocketsRelease();
    func_8032D51C(0);
    func_802ECE94(arg0);
    freeResetTimers();
    return GAME_STATE_TEST_SETUP;
}

static s32 freeLeave(Unk80362690* arg0, s32 reopen) {
    freeRocketsRelease();
    func_8032D51C(0);
    func_802ECE94(arg0);
    pw64_set_split_enabled(0);
    if (sOnline) {
        sLeftFlight = sFlightId;
        sOnline = 0;
    }
    sReopen = reopen;
    // Title menu at once, without the intro flight.
    func_80344258(0);
    func_802EBBB8();
    return GAME_STATE_TITLE;
}

// Returns TRUE when the vehicle took a hit that would cost points in a test.
static s32 freeMovementFrame(Unk80362690* arg0, Unk80362690_Unk0* slot) {
    u8 status = 1;
    s32 hit = FALSE;
    f32 speed;
    u8 wet;

    switch (slot->veh) {
    case VEHICLE_HANG_GLIDER:
        D_803676F0 = (HangGliderData*)slot->vehicleData;
        hangGliderMovementFrame(D_803676F0, arg0->state);
        switch (D_803676F0->unk8C) {
        case 0: status = 1; break;
        case 1: status = 2; break;
        case 2: status = 3; break;
        case 3: status = 4; break;
        case 4: status = 5; break;
        }
        func_802EDAF0(slot, &D_803676F0->unk10, D_803676F0->unk10.m[3][2], D_803676F0->unk1B0, slot->unk24, 1.0f,
                      0.0f, D_803676F0->unk4, D_803676F0->unk8D, D_803676F0->unkE8, status);
        hit = (D_803676F0->unk8D != 0);
        break;
    case VEHICLE_GYROCOPTER:
        D_803676F4 = (GyrocopterData*)slot->vehicleData;
        D_803676F4->fuel = 1.0f;
        gyrocopterMovementFrame(D_803676F4, arg0->state);
        switch (D_803676F4->unkC0) {
        case 0: status = 1; break;
        case 1: status = 2; break;
        case 2: status = 3; break;
        case 3: status = 4; break;
        case 4: status = (D_803676F4->unk5F == 0) ? 2 : 5; break;
        }
        // Elapsed time is passed as 0: a pilot who waits on the start pad would
        // otherwise end the flight after 30 seconds.
        func_802EDAF0(slot, &D_803676F4->unk10, D_803676F4->unk10.m[3][2], D_803676F4->unk1A8, D_803676F4->unk54,
                      D_803676F4->fuel, 0.0f, D_803676F4->unk4, D_803676F4->unkC1, D_803676F4->unkD0, status);
        if (status == 5) {
            slot->unkA = 5;
        }
        hit = (D_803676F4->unkC1 != 0);
        break;
    case VEHICLE_ROCKET_BELT:
        D_803676F8 = (RocketBeltData*)slot->vehicleData;
        D_803676F8->unkF8 = 1.0f;
        speed = D_803676F8->unk1F4; // before a hit slows the pilot down
        rocketBeltMovementFrame(D_803676F8, arg0->state);
        switch (D_803676F8->unk90) {
        case 0: status = 1; break;
        case 1: status = 1; break;
        case 2: status = 3; break;
        case 3: status = 4; break;
        case 4: status = 5; break;
        }
        func_802EDAF0(slot, &D_803676F8->unk10, D_803676F8->unk10.m[3][2], D_803676F8->unk1F4, D_803676F8->unk114,
                      D_803676F8->unkF8, 0.0f, D_803676F8->unk4, D_803676F8->unk91, D_803676F8->unkE8, status);
        hit = (D_803676F8->unk91 != 0) && (speed > FREE_BELT_HIT_SPEED);
        // "Points off" means nothing here, not even for a soft contact.
        if (D_803676F8->unk91 != 0) {
            hudWarningText(-1, 0.0f, 0.0f);
        }
        break;
    case VEHICLE_SKY_DIVING:
        D_80367700 = (SkyDivingData*)slot->vehicleData;
        // No formation to join: straight to the free fall above the island.
        if (D_80367700->unk264 == 1.0f) {
            skydivingBelow(D_80367700);
        }
        skydivingMovementFrame(D_80367700, arg0->state);
        switch (D_80367700->unk70) {
        case 2: status = 5; break;
        case 3: status = 4; break;
        default: status = 1; break;
        }
        func_802EDAF0(slot, &D_80367700->unk10, D_80367700->unk10.m[3][2], D_80367700->unk16C, D_80367700->unk2C4, 1.0f,
                      0.0f, D_80367700->unk4, 0, D_80367700->unkB8, status);
        break;
    case VEHICLE_JUMBLE_HOPPER:
        D_80367708 = (JumbleHopperData*)slot->vehicleData;
        wet = D_80367708->unk4F;
        jumbleHopperMovementFrame(D_80367708, arg0->state);
        status = (D_80367708->unk4C == 0xA) ? 5 : 1;
        func_802EDAF0(slot, &D_80367708->unk74, D_80367708->unk74.m[3][2], D_80367708->unk180, 0.0f, 1.0f, 0.0f,
                      D_80367708->unk4, 0, D_80367708->unk4F, status);
        // A jump into the water.
        hit = (wet == 0) && (D_80367708->unk4F != 0);
        break;
    case VEHICLE_BIRDMAN:
        D_80367704 = (BirdmanData*)slot->vehicleData;
        birdMovementFrame(D_80367704, arg0->state);
        switch (D_80367704->unk104) {
        case 1: status = 3; break;
        case 2: status = 4; break;
        case 3: status = 5; break;
        default: status = 1; break;
        }
        func_802EDAF0(slot, &D_80367704->unk10, D_80367704->unk10.m[3][2], D_80367704->unk224, 0.0f, 1.0f, 0.0f,
                      D_80367704->unk4, 0, D_80367704->unk15C, status);
        break;
    }
    // The same for the other vehicles.
    if (hit) {
        hudWarningText(-1, 0.0f, 0.0f);
    }
    return hit;
}

// The same sequence as after a real flight test (landing message, then the end),
// but without scoring. Returns TRUE when the flight is over.
static s32 freeFlightOver(Unk80362690_Unk0* slot) {
    if (slot->unkA == 5) {
        return TRUE;
    }
    switch (slot->unk7C) {
    case 1:
        if ((D_8034F850 - slot->unk80) >= 1.0f) {
            hud_8031DAA8(1, 2.5f);
            slot->unk7C = 2;
        }
        break;
    case 2:
        if ((D_8034F850 - slot->unk80) >= 3.5f) {
            slot->unk7C = 3;
        }
        break;
    case 3:
        if ((D_8034F850 - slot->unk80) >= 4.0f) {
            hud_8031DAA8(2, 0.5f);
            slot->unk7C = 4;
        }
        break;
    case 4:
        return (D_8034F850 - slot->unk80) >= 4.5f;
    case 5:
        return TRUE;
    }
    return FALSE;
}

static void freeBeginEnd(Unk80362690_Unk0* slot, s32 player) {
    sEndTime[player] = 0.0f;
    sEndLanded[player] = (slot->unkA == 3);
    if (slot->unk79 != 0) {
        switch (slot->veh) {
        case VEHICLE_HANG_GLIDER:
            func_802F041C((HangGliderData*)slot->vehicleData);
            break;
        case VEHICLE_GYROCOPTER:
            func_802F764C((GyrocopterData*)slot->vehicleData);
            break;
        case VEHICLE_ROCKET_BELT:
            func_80325E1C((RocketBeltData*)slot->vehicleData);
            break;
        case VEHICLE_BIRDMAN:
            bird_802CD0F8((BirdmanData*)slot->vehicleData);
            break;
        }
    }
    hudText_8031D8E0(-1, 0.0f, 0.0f);
    hudWarningText(-1, 0.0f, 0.0f);
    hudGetState()->renderFlags = 0;
    hud_8031DAA8(0, 0.0f);
}

// Camera and animation after the end of a flight, as on the results screen.
static void freeEndFrame(Unk80362690_Unk0* slot, s32 player) {
    switch (slot->veh) {
    case VEHICLE_HANG_GLIDER:
        func_802EEB00((HangGliderData*)slot->vehicleData, sEndLanded[player]);
        break;
    case VEHICLE_GYROCOPTER:
        func_802F56B4((GyrocopterData*)slot->vehicleData, sEndLanded[player]);
        break;
    case VEHICLE_ROCKET_BELT:
        func_803273C8((RocketBeltData*)slot->vehicleData, sEndLanded[player]);
        break;
    case VEHICLE_SKY_DIVING:
        skydivingMovementFrame((SkyDivingData*)slot->vehicleData, GAME_STATE_RESULTS);
        break;
    case VEHICLE_BIRDMAN:
        bird_802CEB68((BirdmanData*)slot->vehicleData, sEndLanded[player]);
        break;
    }
    sEndTime[player] += D_8034F854;
}

enum FreePauseChoice {
    FREE_PAUSE_CONTINUE,
    FREE_PAUSE_MAP,
    FREE_PAUSE_RESTART,
    FREE_PAUSE_SELECT,
    FREE_PAUSE_QUIT,
    FREE_PAUSE_REMATCH, // only after a duel
    FREE_ACTIONS
};

#define FREE_PAUSE_ITEMS 5
#define FREE_MENU_GUARD_FRAMES 40

static s32 sPauseIds[FREE_PAUSE_ITEMS] = { 0x21, 0x21, 0x21, 0x21, 0x21 }; // replaced below
static s16 sPauseText[FREE_ACTIONS][20];

static void freeMenuText(s32 action) {
    switch (action) {
    case FREE_PAUSE_CONTINUE:
        splitEncodeBold(freeText("Continue", "Weiter", "Continuer"), sPauseText[action], 16);
        break;
    case FREE_PAUSE_MAP:
        splitEncodeBold(freeText("Map", "Karte", "Carte"), sPauseText[action], 16);
        break;
    case FREE_PAUSE_RESTART:
        splitEncodeBold(freeText("Restart", "Neustart", "Recommencer"), sPauseText[action], 16);
        break;
    case FREE_PAUSE_SELECT:
        splitEncodeBold(freeText("Change", "Auswahl", "Changer"), sPauseText[action], 16);
        break;
    case FREE_PAUSE_QUIT:
        splitEncodeBold(freeText("Quit", "Beenden", "Quitter"), sPauseText[action], 16);
        break;
    case FREE_PAUSE_REMATCH:
        splitEncodeBold(freeText("Rematch", "Revanche", "Revanche"), sPauseText[action], 16);
        break;
    }
}

// The winner's line above the result menu.
static void freeDrawDuelResult(s32 winner) {
    char line[40];
    const char* text;
    u8 r = (winner == 1) ? 0xFF : 0x00;
    u8 g = (winner == 1) ? 0x55 : 0xFF;
    s32 top = sOnline ? 157 : 168;

    if (sOnline) {
        text = (winner - 1 == sLocal) ? freeText("YOU WIN", "DU GEWINNST", "VOUS GAGNEZ")
                                      : freeText("YOU LOSE", "DU VERLIERST", "VOUS PERDEZ");
    } else {
        text = (winner == 1) ? freeText("PLAYER 1 WINS", "SPIELER 1 GEWINNT", "JOUEUR 1 GAGNE")
                             : freeText("PLAYER 2 WINS", "SPIELER 2 GEWINNT", "JOUEUR 2 GAGNE");
    }
    splitPrintBoldCentered(160, top + 10, text, r, g, 0xFF, 0xFF);
    uvSprintf(line, "%d : %d", freeDuelPoints(0), freeDuelPoints(1));
    splitPrintBoldCentered(160, top + 28, line, 0xFF, 0xE6, 0x50, 0xFF);
    if (sOnline && sRematchPeer == sFlightId) {
        splitPrintBoldCentered(160, 80, freeText("Other player wants a rematch", "Mitspieler will Revanche",
                                                  "L'autre veut une revanche"),
                               0x70, 0xFF, 0x90, 0xFF);
    }
}

// The pause menu (winner 0) or what follows a duel (winner 1 or 2). Returns the
// FreePauseChoice. Online *peer is set when the other machine ends the flight
// while this one waits.
static s32 freePauseMenu(Unk80362690* arg0, s32* peer, s32 winner) {
    Camera* camera = D_80362690->unkC[D_80362690->unk9C].unk70;
    HUDState* hud = hudGetState();
    u8 renderFlags = hud->renderFlags;
    s32 actions[FREE_PAUSE_ITEMS];
    s32 count = 0;
    s32 frames = 0;
    s32 y = 72;
    s32 choice;
    s32 i;

    if (winner == 0) {
        for (i = 0; i < FREE_PAUSE_ITEMS; i++) {
            actions[count++] = i;
        }
    } else {
        actions[count++] = FREE_PAUSE_REMATCH;
        actions[count++] = FREE_PAUSE_SELECT;
        actions[count++] = FREE_PAUSE_QUIT;
        y = (count == 3) ? 92 : 100;
    }
    for (i = 0; i < count; i++) {
        freeMenuText(actions[i]);
    }

    sndPlaySfx(SFX_UI_PAUSE);
    hud->renderFlags = HUD_RENDER_DISABLE;
    menuCreateItems(99, y, 6, 1.0f, 1.0f, sPauseIds, count);
    for (i = 0; i < count; i++) {
        menuSetItem(i, sPauseText[actions[i]]);
    }
    menuUtilSetButtonMode(1);
    do {
        uvGfxSetFrameTime(0.000001f);
        if (sOnline) {
            // The flight goes on at the other end: stay in touch.
            *peer = splitFreeOnlinePauseTick(arg0);
            if (*peer != FREE_PEER_OK) {
                choice = -1;
                break;
            }
        }
        choice = menuCheckInputs();
        while (choice != -2 && demoButtonCheck(arg0->unk9C, A_BUTTON) != 0) {
            demo_80323020();
        }
        if (winner != 0) {
            // B does not close the result, and a button still held from the
            // flight does not pick anything.
            frames++;
            if (choice == -1 || (choice >= 0 && frames < FREE_MENU_GUARD_FRAMES)) {
                choice = -2;
            }
        }
        uvGfxBegin();
        uvChan_80204FC4(camera->unk22C);
        func_80314154();
        uvVtxBeginPoly();
        uvVtx(90, y + 8, 0, 0, 0, 0, 0, 0, 0x7F);
        uvVtx(230, y + 8, 0, 0, 0, 0, 0, 0, 0x7F);
        uvVtx(230, y + (count * 19) + 19, 0, 0, 0, 0, 0, 0, 0x7F);
        uvVtx(90, y + (count * 19) + 19, 0, 0, 0, 0, 0, 0, 0x7F);
        uvVtxEndPoly();
        func_803141E4();
        menuRender();
        if (winner != 0) {
            freeDrawDuelResult(winner);
        }
        uvFontGenDlist();
        uvGfxEnd();
    } while (choice == -2 || choice == -3);
    uvGfxSetFrameTime(0.0f);
    menuUtilSetButtonMode(0);
    hud->renderFlags = renderFlags;
    if (choice < 0) {
        return FREE_PAUSE_CONTINUE;
    }
    return actions[choice];
}

// Holds or releases the gyrocopters of all players for the pause.
static void freeHoldGyros(Unk80362690* arg0, s32 hold) {
    static s32 sUsingFuel[FREE_PLAYERS];
    static f32 sUnkE8[FREE_PLAYERS];
    static f32 sUnkF0[FREE_PLAYERS];
    s32 p;

    for (p = 0; p < sPlayers; p++) {
        Unk80362690_Unk0* slot;
        GyrocopterData* gyro;

        if (sPlayers > 1) {
            pw64_player_switch(p);
        }
        slot = &arg0->unkC[arg0->unk9C];
        if (slot->veh != VEHICLE_GYROCOPTER) {
            continue;
        }
        gyro = (GyrocopterData*)slot->vehicleData;
        if (hold) {
            sUsingFuel[p] = gyro->usingFuel;
            sUnkE8[p] = gyro->unkE8;
            sUnkF0[p] = gyro->unkF0;
            gyro->usingFuel = FALSE;
            gyro->unkE8 = 0.0f;
            gyro->unkF0 = 0.0f;
        } else {
            gyro->usingFuel = sUsingFuel[p];
            gyro->unkE8 = sUnkE8[p];
            gyro->unkF0 = sUnkF0[p];
        }
        func_802F50CC(gyro);
    }
    if (sPlayers > 1) {
        pw64_player_switch(freeplayLocalPlayer());
    }
}

s32 freeplayPeerGone(Unk80362690* arg0, s32 reason) {
    if (reason == FREE_PEER_LOST) {
        sNote = FREE_NOTE_LOST;
        // The host keeps its room open for the next guest.
        if (pw64_online_mode() == ONLINE_ROLE_GUEST) {
            pw64_online_disconnect();
        }
    } else {
        sNote = FREE_NOTE_CHANGE;
    }
    sndPlaySfx(SFX_UI_CANCEL);
    return freeLeave(arg0, 1);
}

// Online rematch: both have to want it. Returns TRUE when they do; FALSE when it
// was cancelled or the other one is gone (*peer says so).
static s32 freeRematchWait(Unk80362690* arg0, s32* peer) {
    Camera* camera = D_80362690->unkC[D_80362690->unk9C].unk70;
    s32 frames = 0;
    s32 agreed = FALSE;

    sRematchOwn = sFlightId;
    pw64_online_send_event(ONLINE_EVENT_FREE_REMATCH, sFlightId, 0);
    while (TRUE) {
        uvGfxSetFrameTime(0.000001f);
        *peer = splitFreeOnlinePauseTick(arg0);
        if (*peer != FREE_PEER_OK) {
            break;
        }
        if (sRematchPeer == sFlightId) {
            agreed = TRUE;
            break;
        }
        demo_80323020();
        frames++;
        if (frames > 10 && (gControllerInfo[0].button & ~gControllerInfo[0].prevButton & B_BUTTON) != 0) {
            sndPlaySfx(SFX_UI_CANCEL);
            break;
        }
        if ((frames % 60) == 0) {
            pw64_online_send_event(ONLINE_EVENT_FREE_REMATCH, sFlightId, 0);
        }
        uvGfxBegin();
        uvChan_80204FC4(camera->unk22C);
        freeBeginBoxes();
        splitDrawBoxFill(40, 92, 280, 148, 0x0C, 0x16, 0x2E, 0xE2);
        splitDrawBoxBorder(40, 92, 280, 148, 2, 0xFF, 0xE6, 0x40, 0xFF);
        func_803141E4();
        splitPrintBoldCentered(160, 124, freeText("Waiting for the other player", "Warte auf Mitspieler",
                                                  "En attente de l'autre joueur"),
                               0xFF, 0xFF, 0xFF, 0xFF);
        splitPrintBoldCentered(160, 102, freeText("B Cancel", "B Abbrechen", "B Annuler"), 0xFF, 0xE6, 0x50, 0xFF);
        uvFontGenDlist();
        uvGfxEnd();
    }
    uvGfxSetFrameTime(0.0f);
    if (!agreed) {
        sRematchOwn = 0;
    }
    return agreed;
}

// Both machines start the flight again, as a new flight: what the other one
// still sends from the old one is ignored.
static s32 freeOnlineRematch(Unk80362690* arg0) {
    sFlightId++;
    sLobby.launchSeq = sFlightId;
    if (sFreeSeq <= sFlightId) {
        sFreeSeq = sFlightId + 1;
    }
    sRematchOwn = 0;
    sRematchPeer = 0;
    return freeRestart(arg0);
}

// The menu of a pause (winner 0) or of the end of a duel. Returns the next state.
static s32 freeMenuFlow(Unk80362690* arg0, s32 winner) {
    s32 gameState = GAME_STATE_TEST_UPDATE;
    s32 peer = FREE_PEER_OK;
    s32 restartOwn = FALSE;
    f32 gameTime;
    s32 choice;

    freeHoldGyros(arg0, TRUE);
    uvEventPost(0x12, 0);
    gameTime = D_8034F850;
    sndSetMusicState(MUS_STATE_PAUSE_MENU);

    choice = freePauseMenu(arg0, &peer, winner);
    while (choice == FREE_PAUSE_REMATCH && sOnline && peer == FREE_PEER_OK) {
        if (freeRematchWait(arg0, &peer)) {
            break;
        }
        if (peer == FREE_PEER_OK) {
            choice = freePauseMenu(arg0, &peer, winner); // cancelled
        }
    }
    if (peer != FREE_PEER_OK) {
        choice = FREE_PAUSE_CONTINUE;
    }
    switch (choice) {
    case FREE_PAUSE_MAP:
        uvEventPost(0x17, 0);
        func_8032CC44(arg0);
        uvEventPost(0x18, 0);
        break;
    case FREE_PAUSE_REMATCH:
        gameState = sOnline ? freeOnlineRematch(arg0) : freeRestart(arg0);
        break;
    case FREE_PAUSE_RESTART:
        if (sOnline) {
            restartOwn = TRUE;
        } else {
            gameState = freeRestart(arg0);
        }
        break;
    case FREE_PAUSE_SELECT:
        if (sOnline) {
            pw64_online_send_event(ONLINE_EVENT_FREE_SELECT, sFlightId, 0);
        }
        gameState = freeLeave(arg0, 1);
        break;
    case FREE_PAUSE_QUIT:
        if (sOnline) {
            pw64_online_disconnect();
        }
        gameState = freeLeave(arg0, 0);
        break;
    }
    sndSetMusicState(MUS_STATE_PAUSE_EXIT);
    D_8034F850 = gameTime;
    uvEventPost(0x13, 0);
    // The vehicles are gone after a restart or after leaving.
    if (gameState == GAME_STATE_TEST_UPDATE) {
        freeHoldGyros(arg0, FALSE);
        if (peer != FREE_PEER_OK) {
            return freeplayPeerGone(arg0, peer);
        }
        if (restartOwn) {
            freeplayPlayerRestart(arg0, sLocal);
        }
    }
    return gameState;
}

// Pause during flight, opened by player 1 (online: by this machine's player;
// the other one flies on). Returns the next state.
s32 freeplayPause(Unk80362690* arg0) {
    return freeMenuFlow(arg0, 0);
}

// The duel is decided: who won, and what next. Returns the next state.
s32 freeplayDuelOver(Unk80362690* arg0, s32 winner) {
    return freeMenuFlow(arg0, winner);
}

s32 freeplayWantsPause(Unk80362690* arg0) {
    Unk80362690_Unk0* slot = &arg0->unkC[arg0->unk9C];
    s32 player = freeplayLocalPlayer();

    return sEndTime[player] < 0.0f && sHitTime[player] < 0.0f && (demoButtonPress(arg0->unk9C, START_BUTTON) != 0) &&
           (demoButtonCheck(arg0->unk9C, A_BUTTON) == 0) && (slot->unkA != 3) && (slot->unkA != 4);
}

s32 freeplayPlayerFrame(Unk80362690* arg0, Unk80362690_Unk0* slot, s32 player) {
    if (sEndTime[player] < 0.0f) {
        s32 flying = (slot->unkA == 1); // not already landed or going down

        if (freeMovementFrame(arg0, slot) && flying && !sSelCrashContinue && sHitTime[player] < 0.0f &&
            D_8034F850 - sStartTime[player] > FREE_HIT_GRACE) {
            sHitTime[player] = 0.0f;
        }
        if (freeFlightOver(slot)) {
            freeBeginEnd(slot, player);
        }
    } else {
        freeEndFrame(slot, player);
        if (sEndTime[player] >= FREE_END_SECONDS ||
            (sEndTime[player] >= FREE_END_SKIP_AFTER && demoButtonPress(arg0->unk9C, A_BUTTON | START_BUTTON) != 0)) {
            return TRUE;
        }
    }

    if (sHitTime[player] >= 0.0f) {
        sHitTime[player] += D_8034F854;
        if (sHitTime[player] >= FREE_HIT_SECONDS) {
            return TRUE;
        }
    }
    return FALSE;
}

// One frame with a single player.
s32 freeplayUpdate(Unk80362690* arg0) {
    Unk80362690_Unk0* slot = &arg0->unkC[arg0->unk9C];

    demoLogInput();
    uvEventPost(0xE, 0);
    proxAnimUpdate();
    level_8030BD20();
    env_802E15F0();
    func_802F89A0(D_80362E88);
    windObjFrameUpdate();

    freeRocketsBeforeMove(slot, 0);
    if (freeplayPlayerFrame(arg0, slot, 0)) {
        return freeRestart(arg0);
    }
    freeRocketsFrame(arg0, 1);

    uvEventPost(0x16, 0);
    taskFrameUpdate(&slot->unk2C, slot->unk20);
    func_8033F6F8(&slot->unk2C, &slot->unk2C);
    uvGfxBegin();
    func_8034B624(slot->unk70);
    uvGfxEnd();
    func_80313D74();

    if (freeplayWantsPause(arg0)) {
        return freeplayPause(arg0);
    }
    return GAME_STATE_TEST_UPDATE;
}
