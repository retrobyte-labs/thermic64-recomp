// Rockets in free play (see freerockets.h). Flight, smoke trail, wind, terrain
// hits and explosions are the gyrocopter's own code. A gyrocopter keeps its
// rockets in its vehicle data; every other vehicle gets them from a "launcher",
// a gyrocopter data block of which only the fields of the rockets are used.

#include "freerockets.h"
#include "freeplay.h"
#include "splitscreen.h"

#include <uv_audio.h>
#include <uv_math.h>
#include <uv_string.h>

#include "app/birdman.h"
#include "app/camera.h"
#include "app/demo.h"
#include "app/gyrocopter.h"
#include "app/hang_glider.h"
#include "app/hud.h"
#include "app/jumble_hopper.h"
#include "app/rocket_belt.h"
#include "app/skydiving.h"
#include "app/snd.h"
#include "app/code_7FE00.h"

extern f32 D_8034F850;
extern s32 gFreePlayActive;
extern f32 D_8034F854;

s32 func_802F6EE0(GyrocopterData* arg0);
void func_802F7224(GyrocopterData* arg0);
void func_8030B240(Mtx4F* arg0);
void hudDrawAimReticle(s32 x, s32 y, s32 flag);
s32 uvModelGet(s32 fxId, s32 modelId); // releases an effect with modelId 0xFF

#define ROCKET_PLAYERS 2
#define ROCKET_SLOTS 2
#define ROCKET_FLYING 1
#define ROCKET_HIT 2
#define ROCKET_NO_FX 0xFF
// No hit on a player who has just started.
#define ROCKET_PROTECT_SECONDS 3.0f
// Added to the collision radius of the vehicle: a rocket that passes this close
// counts.
#define ROCKET_HIT_MARGIN 2.0f
#define ROCKET_MESSAGE_SECONDS 2.0f
#define ROCKET_HINT_SECONDS 6.0f
// Tangent of the angle between view and rocket (the rocket starts below it).
#define ROCKET_AIM_TAN 0.105104235f

#define ROCKET_AIM_NONE 0
#define ROCKET_AIM_READY 1
#define ROCKET_AIM_LOADING 2

enum RocketMessage {
    ROCKET_MSG_NONE,
    ROCKET_MSG_HINT,
    ROCKET_MSG_HIT,
    ROCKET_MSG_DOWN,
    ROCKET_MSG_OVERTIME
};

typedef struct {
    Mtx4F* pose;
    u16 objId;
    u8 state;
    f32 speed;
    f32 radius;
} RocketVehicle;

static GyrocopterData sLauncher[ROCKET_PLAYERS] __attribute__((aligned(16)));
// Rockets switched off in the selection: nobody fires, no crosshair, no hint.
static s32 sRocketsOff = FALSE;
// Rockets that are nearly on their way turn a little towards the other player.
static s32 sAssist = FALSE;
// Cosine of the widest angle between rocket and other player that is corrected.
#define ROCKET_ASSIST_COS 0.9903f
#define ROCKET_ASSIST_RANGE 700.0f
// Share of the remaining angle that is turned per second.
#define ROCKET_ASSIST_TURN 2.0f
// Sound of a launcher rocket in flight (the gyrocopter keeps its own in its data).
static u8 sRocketSound[ROCKET_PLAYERS][ROCKET_SLOTS];
// Crosshair height as shown: follows the camera, but without its jitter.
static f32 sAimShown[ROCKET_PLAYERS];
static s32 sAimShownValid[ROCKET_PLAYERS];
// The rockets of each player: the own gyrocopter data or the launcher.
static GyrocopterData* sRack[ROCKET_PLAYERS];
static Vec3F sFrom[ROCKET_PLAYERS][ROCKET_SLOTS];
static s32 sFromState[ROCKET_PLAYERS][ROCKET_SLOTS];
static Vec3F sTarget[ROCKET_PLAYERS];
static f32 sTargetRadius[ROCKET_PLAYERS];
static s32 sHittable[ROCKET_PLAYERS];
static s32 sPoints[ROCKET_PLAYERS];
static f32 sProtect[ROCKET_PLAYERS];
static s32 sMessage[ROCKET_PLAYERS];
static f32 sMessageTime[ROCKET_PLAYERS];
static s32 sAim[ROCKET_PLAYERS];
static s32 sAimY[ROCKET_PLAYERS];
static s32 sPlayers = 1;

// Over the internet (see freerockets.h).
#define ROCKET_WORDS 21 // what a state packet carries: score, clock, verdict, 2 x 7 per rocket
#define ROCKET_WORD_ROCKET 3
#define ROCKET_WORDS_PER_ROCKET 7
#define ROCKET_REMOTE_COOLDOWN 5.0f // no second hit while the other one is shot down and starts again
static u32 sRemoteWords[ROCKET_WORDS];
static s32 sRemoteAlive = FALSE;  // the other one's packets are there
static s32 sRemoteValid = FALSE;  // and say where it is
static s32 sRemoteSlot[ROCKET_SLOTS]; // the other one's rocket i flies as slot sRemoteSlot[i] of its launcher
static u32 sHitsSent = 0;
static u32 sHitsSeen = 0;

// The duel (see freerockets.h): what was chosen, and how it stands.
static s32 sDuelMode = FREE_DUEL_OFF;
static s32 sDuelValue = 0;
static f32 sDuelClock = 0.0f;
static s32 sDuelResult = 0;
static s32 sDuelOvertime = FALSE;

static const char* rocketText(const char* en, const char* de, const char* fr) {
    switch (splitUiLanguage()) {
    case UI_LANG_DE: return de;
    case UI_LANG_FR: return fr;
    default:         return en;
    }
}

static void rocketMessage(s32 player, s32 message, f32 seconds) {
    sMessage[player] = message;
    sMessageTime[player] = seconds;
}

// ---- sound of the launcher's rockets --------------------------------------
// The same emitter the gyrocopter uses: it plays while the rocket flies and is
// released as soon as the rocket is gone, so nothing keeps sounding.
static void rocketSoundStop(s32 player, s32 i) {
    u8 id = sRocketSound[player][i];

    if (id != 0xFF) {
        uvEmitterSetVol(id, 0.0f);
        uvEmitterRelease(id);
        sRocketSound[player][i] = 0xFF;
    }
}

static void rocketSoundStopAll(s32 player) {
    s32 i;

    for (i = 0; i < ROCKET_SLOTS; i++) {
        rocketSoundStop(player, i);
    }
}

static void rocketSoundStart(s32 player, s32 i) {
    u8 id;

    rocketSoundStop(player, i);
    id = uvEmitterLookup();
    if (id == 0xFF) {
        return;
    }
    uvEmitterFromModel(id, SFX_GYRO_MISSILE_FIRE);
    uvEmitterSetVol(id, 0.6f);
    uvEmitterProps(id, EMITTER_PROP_NEAR(0.0f), EMITTER_PROP_FAR(1000.0f), EMITTER_PROP_ATTR(0x18),
                   EMITTER_PROP_END);
    sRocketSound[player][i] = id;
}

// Once per frame after the launcher moved its rockets.
static void rocketSoundUpdate(s32 player, GyrocopterData* rack) {
    s32 i;

    for (i = 0; i < ROCKET_SLOTS; i++) {
        u8 id = sRocketSound[player][i];
        s32 state = rack->unk690[i].unk48;

        if (id == 0xFF) {
            continue;
        }
        if (state == ROCKET_FLYING) {
            uvEmitterSetVol(id, 1.0f);
            uvEmitterSetMatrix(id, &rack->unk690[i].unk0);
            uvEmitterTrigger(id);
        } else if (state == ROCKET_HIT) {
            uvEmitterSetMatrix(id, &rack->unk690[i].unk0);
        } else {
            rocketSoundStop(player, i);
        }
    }
}

void freeRocketsEnable(s32 on) {
    s32 p;

    sRocketsOff = !on;
    for (p = 0; p < ROCKET_PLAYERS && sRocketsOff; p++) {
        if (sMessage[p] == ROCKET_MSG_HINT) {
            rocketMessage(p, ROCKET_MSG_NONE, 0.0f);
        }
    }
}

void freeRocketsAssist(s32 on) {
    sAssist = on;
}

s32 freeRocketsEnabled(void) {
    return !sRocketsOff;
}

// While the rockets are off the gyrocopter finds no free rocket either.
RECOMP_PATCH s32 func_802F6E74(GyrocopterData* gcData) {
    s32 i;

    if (gFreePlayActive && sRocketsOff) {
        return -1;
    }
    if ((D_8034F850 - gcData->unk738) < 0.5f) {
        return -1;
    }
    for (i = 0; i < ROCKET_SLOTS; i++) {
        if (gcData->unk690[i].unk48 == 0) {
            break;
        }
    }
    if (i == ROCKET_SLOTS) {
        return -1;
    }
    return i;
}

void freeRocketsReset(void) {
    s32 p;
    s32 i;

    for (p = 0; p < ROCKET_PLAYERS; p++) {
        for (i = 0; i < ROCKET_SLOTS; i++) {
            rocketSoundStop(p, i);
            sRocketSound[p][i] = 0xFF;
            sLauncher[p].unk690[i].unk48 = 0;
            sLauncher[p].unk690[i].unk44 = 0.0f;
            sLauncher[p].unk690[i].unk4C = ROCKET_NO_FX;
            sLauncher[p].unk690[i].unk4D = ROCKET_NO_FX;
            sLauncher[p].unk690[i].unk4E = ROCKET_NO_FX;
            sFromState[p][i] = 0;
        }
        sLauncher[p].unk738 = 0.0f;
        sRack[p] = NULL;
        sHittable[p] = FALSE;
        sPoints[p] = 0;
        sProtect[p] = ROCKET_PROTECT_SECONDS;
        sAim[p] = ROCKET_AIM_NONE;
        sAimShownValid[p] = FALSE;
        if (sRocketsOff) {
            rocketMessage(p, ROCKET_MSG_NONE, 0.0f);
        } else {
            rocketMessage(p, ROCKET_MSG_HINT, ROCKET_HINT_SECONDS);
        }
    }
    for (i = 0; i < ROCKET_SLOTS; i++) {
        sRemoteSlot[i] = -1;
    }
    for (i = 0; i < ROCKET_WORDS; i++) {
        sRemoteWords[i] = 0;
    }
    sRemoteAlive = FALSE;
    sRemoteValid = FALSE;
    sHitsSent = 0;
    sHitsSeen = 0;
    sDuelClock = 0.0f;
    sDuelResult = 0;
    sDuelOvertime = FALSE;
}

void freeDuelConfigure(s32 mode, s32 value) {
    sDuelMode = mode;
    sDuelValue = value;
}

s32 freeDuelMode(void) {
    return sDuelMode;
}

s32 freeDuelValue(void) {
    return sDuelValue;
}

s32 freeDuelResult(void) {
    return sDuelResult;
}

s32 freeDuelPoints(s32 player) {
    return (player >= 0 && player < ROCKET_PLAYERS) ? sPoints[player] : 0;
}

f32 freeDuelClock(void) {
    return sDuelClock;
}

// Has the duel been decided? A tie goes on until one of them scores.
static void rocketDuelCheck(s32 decide) {
    s32 a = sPoints[0];
    s32 b = sPoints[1];
    s32 over = FALSE;

    if (sDuelMode == FREE_DUEL_POINTS) {
        over = (a >= sDuelValue || b >= sDuelValue) && a != b;
    } else if (sDuelMode == FREE_DUEL_TIME && sDuelClock >= (f32)sDuelValue) {
        over = (a != b);
        if (!over && !sDuelOvertime) {
            sDuelOvertime = TRUE;
            rocketMessage(0, ROCKET_MSG_OVERTIME, ROCKET_MESSAGE_SECONDS + 1.0f);
            rocketMessage(1, ROCKET_MSG_OVERTIME, ROCKET_MESSAGE_SECONDS + 1.0f);
        }
    }
    if (over && decide) {
        sDuelResult = (a > b) ? 1 : 2;
    }
}

// The glow of a rocket in flight stays in the world unless it is released.
static void rocketRemoveGlow(GyrocopterData* rack, s32 i) {
    if (rack->unk690[i].unk48 == ROCKET_FLYING && rack->unk690[i].unk4E != ROCKET_NO_FX) {
        uvModelGet(rack->unk690[i].unk4E, ROCKET_NO_FX);
        rack->unk690[i].unk4E = ROCKET_NO_FX;
    }
}

static void rocketRemoveGlows(GyrocopterData* rack) {
    s32 i;

    for (i = 0; i < ROCKET_SLOTS; i++) {
        rocketRemoveGlow(rack, i);
    }
}

void freeRocketsRelease(void) {
    s32 p;
    s32 i;

    for (p = 0; p < ROCKET_PLAYERS; p++) {
        rocketRemoveGlows(&sLauncher[p]);
        rocketSoundStopAll(p);
        for (i = 0; i < ROCKET_SLOTS; i++) {
            sLauncher[p].unk690[i].unk48 = 0;
        }
        sRack[p] = NULL;
        sAim[p] = ROCKET_AIM_NONE;
        sMessage[p] = ROCKET_MSG_NONE;
    }
}

void freeRocketsDrop(Unk80362690_Unk0* slot, s32 player) {
    // A gyrocopter's rockets are part of its data, which is about to be reset.
    if (slot->veh == VEHICLE_GYROCOPTER) {
        rocketRemoveGlows((GyrocopterData*)slot->vehicleData);
    }
    rocketSoundStopAll(player);
    sProtect[player] = ROCKET_PROTECT_SECONDS;
    sAim[player] = ROCKET_AIM_NONE;
}

static s32 rocketReadVehicle(Unk80362690_Unk0* slot, RocketVehicle* out) {
    switch (slot->veh) {
    case VEHICLE_HANG_GLIDER: {
        HangGliderData* hg = (HangGliderData*)slot->vehicleData;

        out->pose = &hg->unk10;
        out->objId = hg->objId;
        out->state = hg->unk2;
        out->speed = hg->unk1B0;
        out->radius = 3.2f;
        return TRUE;
    }
    case VEHICLE_ROCKET_BELT: {
        RocketBeltData* rb = (RocketBeltData*)slot->vehicleData;

        out->pose = &rb->unk10;
        out->objId = rb->objId;
        out->state = rb->unk2;
        out->speed = rb->unk1F4;
        out->radius = 1.6f;
        return TRUE;
    }
    case VEHICLE_GYROCOPTER: {
        GyrocopterData* gc = (GyrocopterData*)slot->vehicleData;

        out->pose = &gc->unk10;
        out->objId = gc->objId;
        out->state = gc->unk2;
        out->speed = gc->unk1A8;
        out->radius = 3.2f;
        return TRUE;
    }
    case VEHICLE_SKY_DIVING: {
        SkyDivingData* sd = (SkyDivingData*)slot->vehicleData;

        out->pose = &sd->unk10;
        out->objId = sd->objId;
        out->state = sd->unk2;
        out->speed = sd->unk16C;
        out->radius = 1.6f;
        return TRUE;
    }
    case VEHICLE_JUMBLE_HOPPER: {
        JumbleHopperData* jh = (JumbleHopperData*)slot->vehicleData;

        out->pose = &jh->unk74;
        out->objId = jh->objId;
        out->state = jh->unk2;
        out->speed = jh->unk180;
        out->radius = 1.6f;
        return TRUE;
    }
    case VEHICLE_BIRDMAN: {
        BirdmanData* bm = (BirdmanData*)slot->vehicleData;

        out->pose = &bm->unk10;
        out->objId = bm->objId;
        out->state = bm->unk2;
        out->speed = bm->unk224;
        out->radius = 2.0f;
        return TRUE;
    }
    }
    return FALSE;
}

static GyrocopterData* rocketRack(Unk80362690_Unk0* slot, s32 player) {
    if (slot->veh == VEHICLE_GYROCOPTER) {
        return (GyrocopterData*)slot->vehicleData;
    }
    return &sLauncher[player];
}

void freeRocketsBeforeMove(Unk80362690_Unk0* slot, s32 player) {
    GyrocopterData* rack = rocketRack(slot, player);
    s32 i;

    for (i = 0; i < ROCKET_SLOTS; i++) {
        sFromState[player][i] = rack->unk690[i].unk48;
        sFrom[player][i].x = rack->unk690[i].unk0.m[3][0];
        sFrom[player][i].y = rack->unk690[i].unk0.m[3][1];
        sFrom[player][i].z = rack->unk690[i].unk0.m[3][2];
    }
}

// Where the rocket will appear on this player's screen. The camera may belong to
// a half or to the whole picture.
static s32 rocketAimHeight(Camera* camera) {
    f32 center = (f32)(camera->viewY0 + camera->viewY1) * 0.5f;
    f32 half = (f32)(camera->viewY1 - camera->viewY0) * 0.5f;

    if (camera->clipY0 >= -0.001f) {
        return (s32)center;
    }
    return (s32)(center + ((half * ROCKET_AIM_TAN * camera->unk20) / camera->clipY0));
}

// The camera swings with the vehicle: the crosshair follows it softly instead of
// jumping with every small movement.
static s32 rocketAimSmooth(s32 player, s32 target) {
    if (!sAimShownValid[player]) {
        sAimShown[player] = (f32)target;
        sAimShownValid[player] = TRUE;
    } else {
        f32 step = (f32)target - sAimShown[player];

        if (step > 40.0f || step < -40.0f) {
            sAimShown[player] = (f32)target;
        } else {
            sAimShown[player] += step * 0.15f;
        }
    }
    return (s32)sAimShown[player];
}

// Turns the three axes of a rocket's matrix about a unit axis.
static void rocketTurn(Mtx4F* m, f32 ax, f32 ay, f32 az, f32 angle) {
    f32 c = uvCosF(angle);
    f32 s = uvSinF(angle);
    s32 r;

    for (r = 0; r < 3; r++) {
        f32 x = m->m[r][0];
        f32 y = m->m[r][1];
        f32 z = m->m[r][2];
        f32 dot = (ax * x) + (ay * y) + (az * z);

        m->m[r][0] = (x * c) + (((ay * z) - (az * y)) * s) + (ax * dot * (1.0f - c));
        m->m[r][1] = (y * c) + (((az * x) - (ax * z)) * s) + (ay * dot * (1.0f - c));
        m->m[r][2] = (z * c) + (((ax * y) - (ay * x)) * s) + (az * dot * (1.0f - c));
    }
}

// A rocket of this player that already points almost at the other one turns a
// little towards him, so a good aim hits and a near miss often does too.
static void rocketAssist(GyrocopterData* rack, s32 player) {
    s32 other = 1 - player;
    f32 share = ROCKET_ASSIST_TURN * D_8034F854;
    s32 i;

    if (!sAssist || !sHittable[other]) {
        return;
    }
    if (share > 1.0f) {
        share = 1.0f;
    }
    for (i = 0; i < ROCKET_SLOTS; i++) {
        Mtx4F* m = &rack->unk690[i].unk0;
        f32 vx;
        f32 vy;
        f32 vz;
        f32 len;
        f32 dx;
        f32 dy;
        f32 dz;
        f32 cosA;
        f32 ax;
        f32 ay;
        f32 az;
        f32 sinA;

        if (rack->unk690[i].unk48 != ROCKET_FLYING) {
            continue;
        }
        vx = sTarget[other].x - m->m[3][0];
        vy = sTarget[other].y - m->m[3][1];
        vz = sTarget[other].z - m->m[3][2];
        len = uvSqrtF((vx * vx) + (vy * vy) + (vz * vz));
        if (len < 15.0f || len > ROCKET_ASSIST_RANGE) {
            continue;
        }
        vx /= len;
        vy /= len;
        vz /= len;
        dx = m->m[1][0];
        dy = m->m[1][1];
        dz = m->m[1][2];
        cosA = (dx * vx) + (dy * vy) + (dz * vz);
        if (cosA < ROCKET_ASSIST_COS || cosA > 0.99999f) {
            continue;
        }
        ax = (dy * vz) - (dz * vy);
        ay = (dz * vx) - (dx * vz);
        az = (dx * vy) - (dy * vx);
        sinA = uvSqrtF((ax * ax) + (ay * ay) + (az * az));
        if (sinA < 0.00001f) {
            continue;
        }
        // Within about 8 degrees the angle is as good as its sine.
        rocketTurn(m, ax / sinA, ay / sinA, az / sinA, sinA * share);
    }
}

// One player's part of the frame: where the vehicle is, fire, move the launcher.
static void rocketPlayerFrame(Unk80362690* arg0, s32 player) {
    Unk80362690_Unk0* slot = &arg0->unkC[arg0->unk9C];
    RocketVehicle veh;
    GyrocopterData* rack;
    s32 flying;
    s32 allowed;

    if (sProtect[player] > 0.0f) {
        sProtect[player] -= D_8034F854;
    }
    if (sMessageTime[player] > 0.0f) {
        sMessageTime[player] -= D_8034F854;
        if (sMessageTime[player] <= 0.0f) {
            sMessage[player] = ROCKET_MSG_NONE;
        }
    }

    sRack[player] = NULL;
    sHittable[player] = FALSE;
    sAim[player] = ROCKET_AIM_NONE;
    if (slot->vehicleData == NULL || !rocketReadVehicle(slot, &veh)) {
        return;
    }
    rack = rocketRack(slot, player);
    sRack[player] = rack;
    sTarget[player].x = veh.pose->m[3][0];
    sTarget[player].y = veh.pose->m[3][1];
    sTarget[player].z = veh.pose->m[3][2];
    sTargetRadius[player] = veh.radius;

    flying = freeplayInFlight(player) && slot->unkA == 1;
    sHittable[player] = flying && sProtect[player] <= 0.0f;

    allowed = flying && !sRocketsOff;
    if (slot->veh == VEHICLE_GYROCOPTER) {
        // As with Z: only in the air.
        allowed = allowed && rack->unkC0 == 0 && rack->unkDC > 1.0f;
        // The game's own crosshair (while Z is held) would be a second one.
        hudGetState()->renderFlags &= ~HUD_RENDER_RETICLE;
    } else {
        s32 r;
        s32 c;

        for (r = 0; r < 4; r++) {
            for (c = 0; c < 4; c++) {
                rack->unk10.m[r][c] = veh.pose->m[r][c];
            }
        }
        rack->objId = veh.objId;
        rack->unk2 = veh.state;
        rack->unk1A8 = veh.speed;
        rack->camera = slot->unk70;
    }

    if (allowed) {
        sAim[player] = (func_802F6E74(rack) >= 0) ? ROCKET_AIM_READY : ROCKET_AIM_LOADING;
        sAimY[player] = rocketAimSmooth(player, rocketAimHeight(slot->unk70));
        if (demoButtonPress(arg0->unk9C, L_TRIG) != 0 && func_802F6EE0(rack) != 0 &&
            slot->veh != VEHICLE_GYROCOPTER) {
            s32 n;

            // The gyrocopter has its own sound for this.
            for (n = 0; n < ROCKET_SLOTS; n++) {
                if (rack->unk690[n].unk48 == ROCKET_FLYING && sRocketSound[player][n] == 0xFF) {
                    rocketSoundStart(player, n);
                }
            }
        }
    }

    rocketAssist(rack, player);
    // The gyrocopter moves its rockets itself.
    if (slot->veh != VEHICLE_GYROCOPTER) {
        func_802F7224(rack);
        rocketSoundUpdate(player, rack);
    }
}

// Did the way from a to b pass the point c closer than radius?
static s32 rocketPassed(const Vec3F* a, const Vec3F* b, const Vec3F* c, f32 radius) {
    f32 dx = b->x - a->x;
    f32 dy = b->y - a->y;
    f32 dz = b->z - a->z;
    f32 len = (dx * dx) + (dy * dy) + (dz * dz);
    f32 t = 0.0f;
    f32 ex;
    f32 ey;
    f32 ez;

    if (len > 0.0001f) {
        t = (((c->x - a->x) * dx) + ((c->y - a->y) * dy) + ((c->z - a->z) * dz)) / len;
        if (t < 0.0f) {
            t = 0.0f;
        } else if (t > 1.0f) {
            t = 1.0f;
        }
    }
    ex = (a->x + (dx * t)) - c->x;
    ey = (a->y + (dy * t)) - c->y;
    ez = (a->z + (dz * t)) - c->z;
    return (ex * ex) + (ey * ey) + (ez * ez) < (radius * radius);
}

// A hit: the victim starts again. Over the internet the other machine is told.
static void rocketHitVictim(s32 victim) {
    if (freeplayOnline()) {
        sHitsSent++;
        pw64_online_send_event(ONLINE_EVENT_FREE_HIT, freeplayFlightId(), sHitsSent);
        // Out of play for a while: shot down, and then the protection after the start.
        sProtect[victim] = ROCKET_REMOTE_COOLDOWN;
    } else {
        freeplayShotDown(victim);
    }
}

static void rocketCheckHits(s32 shooter, s32 victim) {
    GyrocopterData* rack = sRack[shooter];
    s32 i;

    if (rack == NULL) {
        return;
    }
    for (i = 0; i < ROCKET_SLOTS && sHittable[victim] && sDuelResult == 0; i++) {
        s32 now = rack->unk690[i].unk48;
        Mtx4F* mat = &rack->unk690[i].unk0;
        const Vec3F* from;
        Vec3F to;

        // In flight, or it burst this frame (perhaps on the victim).
        if (now != ROCKET_FLYING && now != ROCKET_HIT) {
            continue;
        }
        if (rack->unk690[i].unk44 == D_8034F850) {
            // Just fired: it starts ahead of the shooter, so look from there,
            // or a shot at point-blank range would miss.
            from = &sTarget[shooter];
        } else if (sFromState[shooter][i] == ROCKET_FLYING) {
            from = &sFrom[shooter][i];
        } else {
            continue; // burst in an earlier frame
        }
        to.x = mat->m[3][0];
        to.y = mat->m[3][1];
        to.z = mat->m[3][2];
        if (!rocketPassed(from, &to, &sTarget[victim], sTargetRadius[victim] + ROCKET_HIT_MARGIN)) {
            continue;
        }
        if (now == ROCKET_FLYING) {
            rocketRemoveGlow(rack, i);
            rack->unk690[i].unk48 = ROCKET_HIT;
            func_8030B240(mat);
        }
        // Explosion on the vehicle that was hit.
        func_802F8BF8(1, 2, 0, sTarget[victim].x, sTarget[victim].y, sTarget[victim].z);
        sHittable[victim] = FALSE;
        sAim[victim] = ROCKET_AIM_NONE;
        sPoints[shooter]++;
        rocketHitVictim(victim);
        rocketMessage(shooter, ROCKET_MSG_HIT, ROCKET_MESSAGE_SECONDS);
        rocketMessage(victim, ROCKET_MSG_DOWN, ROCKET_MESSAGE_SECONDS + 0.5f);
    }
}

void freeRocketsFrame(Unk80362690* arg0, s32 players) {
    s32 p;

    sPlayers = players;
    freeplayRefillFilm();
    if (freeplayOnline()) {
        return;
    }
    for (p = 0; p < players; p++) {
        if (players > 1) {
            pw64_player_switch(p);
        }
        rocketPlayerFrame(arg0, p);
    }
    if (players > 1) {
        rocketCheckHits(0, 1);
        rocketCheckHits(1, 0);
        if (sDuelMode != FREE_DUEL_OFF && sDuelResult == 0) {
            sDuelClock += D_8034F854;
            rocketDuelCheck(TRUE);
        }
    }
}

// ---- over the internet ----------------------------------------------------
// Every machine flies its own rockets with the game's code and looks for hits
// itself: the shooter knows best what it aimed at. The other machine hears of a
// hit in an event, sees the rockets of the other one as they are in its packets
// and shows them with the same effects. The host keeps the clock and says who
// won; the guest follows.

typedef union {
    f32 f;
    u32 u;
} RocketWord;

static u32 rocketBits(f32 value) {
    RocketWord w;

    w.f = value;
    return w.u;
}

static f32 rocketFloat(u32 bits) {
    RocketWord w;

    w.u = bits;
    return w.f;
}

static f32 rocketRadiusOf(u32 veh) {
    switch (veh) {
    case VEHICLE_HANG_GLIDER:
    case VEHICLE_GYROCOPTER:
        return 3.2f;
    case VEHICLE_BIRDMAN:
        return 2.0f;
    default:
        return 1.6f;
    }
}

void freeRocketsOnlineSend(u32* words) {
    s32 local = freeplayLocalPlayer();
    GyrocopterData* rack = sRack[local];
    s32 i;

    for (i = 0; i < ROCKET_WORDS; i++) {
        words[i] = 0;
    }
    words[0] = (u32)sPoints[local];
    words[1] = rocketBits(sDuelClock);
    words[2] = (u32)sDuelResult;
    for (i = 0; i < ROCKET_SLOTS && rack != NULL; i++) {
        Mtx4F* mat = &rack->unk690[i].unk0;
        u32* w = &words[ROCKET_WORD_ROCKET + (i * ROCKET_WORDS_PER_ROCKET)];

        if (rack->unk690[i].unk48 != ROCKET_FLYING) {
            continue;
        }
        w[0] = 1;
        w[1] = rocketBits(mat->m[3][0]);
        w[2] = rocketBits(mat->m[3][1]);
        w[3] = rocketBits(mat->m[3][2]);
        w[4] = rocketBits(mat->m[1][0]);
        w[5] = rocketBits(mat->m[1][1]);
        w[6] = rocketBits(mat->m[1][2]);
    }
}

void freeRocketsOnlineReceive(const u32* words, const f32* pose, s32 poseValid, s32 flying, u32 veh, s32 fromHost) {
    s32 remote = 1 - freeplayLocalPlayer();
    s32 i;

    for (i = 0; i < ROCKET_WORDS; i++) {
        sRemoteWords[i] = words[i];
    }
    sRemoteAlive = TRUE;
    sPoints[remote] = (s32)words[0];
    if (fromHost) {
        sDuelClock = rocketFloat(words[1]);
        if (words[2] == 1 || words[2] == 2) {
            sDuelResult = (s32)words[2];
        }
    }
    sRemoteValid = poseValid;
    if (poseValid) {
        sTarget[remote].x = pose[12];
        sTarget[remote].y = pose[13];
        sTarget[remote].z = pose[14];
        sTargetRadius[remote] = rocketRadiusOf(veh);
    }
    if (!flying) {
        // Waiting, landed or starting again: the protection begins once it flies.
        sProtect[remote] = ROCKET_PROTECT_SECONDS;
    }
    sHittable[remote] = poseValid && flying && sProtect[remote] <= 0.0f;
}

void freeRocketsOnlineLost(void) {
    sRemoteAlive = FALSE;
    sRemoteValid = FALSE;
}

// The other one's rocket as a rocket of its launcher: the game's own effects.
static void rocketPlaceRemote(GyrocopterData* rack, s32 k, const u32* w) {
    Mtx4F* mat = &rack->unk690[k].unk0;
    f32 fx = rocketFloat(w[4]);
    f32 fy = rocketFloat(w[5]);
    f32 fz = rocketFloat(w[6]);
    f32 len = uvSqrtF((fx * fx) + (fy * fy) + (fz * fz));
    f32 rx;
    f32 ry;
    f32 rz;
    f32 refZ;
    f32 refY;
    f32 rlen;

    if (len < 0.01f) {
        return;
    }
    fx /= len;
    fy /= len;
    fz /= len;
    refZ = (fz > 0.99f || fz < -0.99f) ? 0.0f : 1.0f;
    refY = 1.0f - refZ;
    // right = forward x reference, up = right x forward
    rx = (fy * refZ) - (fz * refY);
    ry = (fz * 0.0f) - (fx * refZ);
    rz = (fx * refY) - (fy * 0.0f);
    rlen = uvSqrtF((rx * rx) + (ry * ry) + (rz * rz));
    if (rlen < 0.0001f) {
        return;
    }
    rx /= rlen;
    ry /= rlen;
    rz /= rlen;
    mat->m[0][0] = rx;
    mat->m[0][1] = ry;
    mat->m[0][2] = rz;
    mat->m[0][3] = 0.0f;
    mat->m[1][0] = fx;
    mat->m[1][1] = fy;
    mat->m[1][2] = fz;
    mat->m[1][3] = 0.0f;
    mat->m[2][0] = (ry * fz) - (rz * fy);
    mat->m[2][1] = (rz * fx) - (rx * fz);
    mat->m[2][2] = (rx * fy) - (ry * fx);
    mat->m[2][3] = 0.0f;
    mat->m[3][0] = rocketFloat(w[1]);
    mat->m[3][1] = rocketFloat(w[2]);
    mat->m[3][2] = rocketFloat(w[3]);
    mat->m[3][3] = 1.0f;
}

static void rocketMirrorRemote(Unk80362690* arg0, s32 remote) {
    GyrocopterData* rack = &sLauncher[remote];
    s32 i;
    s32 r;
    s32 c;

    // What the game needs to start a rocket; the place is replaced at once.
    rack->camera = arg0->unkC[arg0->unk9C].unk70;
    for (r = 0; r < 4; r++) {
        for (c = 0; c < 4; c++) {
            rack->unk10.m[r][c] = (r == c) ? 1.0f : 0.0f;
        }
    }
    rack->unk10.m[3][0] = sTarget[remote].x;
    rack->unk10.m[3][1] = sTarget[remote].y;
    rack->unk10.m[3][2] = sTarget[remote].z;

    for (i = 0; i < ROCKET_SLOTS; i++) {
        const u32* w = &sRemoteWords[ROCKET_WORD_ROCKET + (i * ROCKET_WORDS_PER_ROCKET)];
        s32 k = sRemoteSlot[i];

        if (sRemoteAlive && w[0] == 1) {
            if (k < 0) {
                s32 n;

                rack->unk738 = -100.0f;
                if (func_802F6EE0(rack) != 0) {
                    for (n = 0; n < ROCKET_SLOTS; n++) {
                        s32 taken = FALSE;
                        s32 j;

                        for (j = 0; j < ROCKET_SLOTS; j++) {
                            taken |= (sRemoteSlot[j] == n);
                        }
                        if (!taken && rack->unk690[n].unk48 == ROCKET_FLYING && rack->unk690[n].unk44 == D_8034F850) {
                            sRemoteSlot[i] = n;
                            k = n;
                            break;
                        }
                    }
                }
            }
            if (k >= 0 && rack->unk690[k].unk48 == ROCKET_FLYING) {
                rocketPlaceRemote(rack, k, w);
            }
        } else if (k >= 0) {
            // Burst or gone at the other end.
            if (rack->unk690[k].unk48 == ROCKET_FLYING) {
                rocketRemoveGlow(rack, k);
                rack->unk690[k].unk48 = ROCKET_HIT;
                rack->unk690[k].unk44 = D_8034F850;
            }
            sRemoteSlot[i] = -1;
        }
    }
    func_802F7224(rack);
}

void freeRocketsOnlineFrame(Unk80362690* arg0, s32 local) {
    s32 remote = 1 - local;
    s32 host = (local == 0);

    sPlayers = 2;
    freeplayRefillFilm();
    pw64_player_switch(local);
    rocketPlayerFrame(arg0, local);
    rocketMirrorRemote(arg0, remote);

    // The other one's protection runs down here.
    if (sRemoteValid && sProtect[remote] > 0.0f) {
        sProtect[remote] -= D_8034F854;
    }
    sHittable[remote] = sRemoteValid && sProtect[remote] <= 0.0f && sRemoteAlive;
    rocketCheckHits(local, remote);

    if (sDuelMode != FREE_DUEL_OFF && sDuelResult == 0) {
        if (host) {
            sDuelClock += D_8034F854;
        }
        rocketDuelCheck(host);
    }
}

// The other machine says it hit this player.
void freeRocketsOnlineHit(u32 counter) {
    s32 local = freeplayLocalPlayer();

    if (counter <= sHitsSeen) {
        return;
    }
    sHitsSeen = counter;
    if (!sHittable[local] || sDuelResult != 0) {
        return;
    }
    sHittable[local] = FALSE;
    func_802F8BF8(1, 2, 0, sTarget[local].x, sTarget[local].y, sTarget[local].z);
    freeplayShotDown(local);
    rocketMessage(local, ROCKET_MSG_DOWN, ROCKET_MESSAGE_SECONDS + 0.5f);
}

void freeRocketsDrawHud(s32 player) {
    const char* text = NULL;
    s32 split = (gSplitRenderPlayer >= 0);
    s32 yBase = 0;
    char line[24];

    if (freeplayOnline()) {
        player = freeplayLocalPlayer();
        split = FALSE;
    }
    if (player < 0 || player >= ROCKET_PLAYERS) {
        return;
    }
    if (split) {
        yBase = (player == 0) ? SPLIT_P1_Y0 : SPLIT_P2_Y0;
        splitSetHudScissor(player);
    }
    if (sAim[player] != ROCKET_AIM_NONE) {
        // Yellow when a rocket is ready, black while loading.
        hudDrawAimReticle(0, sAimY[player] - 125, (sAim[player] == ROCKET_AIM_READY) ? 0 : 1);
    }
    if (split && sPlayers > 1) {
        const char* hits = rocketText("HITS", "TREFFER", "TOUCHES");

        if (sDuelMode == FREE_DUEL_POINTS) {
            uvSprintf(line, "%s %d/%d", hits, sPoints[player], sDuelValue);
        } else if (sDuelMode == FREE_DUEL_TIME) {
            s32 left = sDuelValue - (s32)sDuelClock;

            if (left < 0) {
                left = 0;
            }
            uvSprintf(line, "%s %d  %d:%d%d", hits, sPoints[player], left / 60, (left % 60) / 10, left % 10);
        } else {
            uvSprintf(line, "%s %d", hits, sPoints[player]);
        }
        splitPrintBoldCentered(160, yBase + 105, line, 0xFF, 0xE6, 0x50, 0xFF);
    }
    if (!split && freeplayOnline()) {
        const char* hits = rocketText("HITS", "TREFFER", "TOUCHES");

        if (sDuelMode == FREE_DUEL_POINTS) {
            uvSprintf(line, "%s %d : %d  /%d", hits, sPoints[player], sPoints[1 - player], sDuelValue);
        } else if (sDuelMode == FREE_DUEL_TIME) {
            s32 left = sDuelValue - (s32)sDuelClock;

            if (left < 0) {
                left = 0;
            }
            uvSprintf(line, "%s %d : %d  %d:%d%d", hits, sPoints[player], sPoints[1 - player], left / 60,
                      (left % 60) / 10, left % 10);
        } else {
            uvSprintf(line, "%s %d : %d", hits, sPoints[player], sPoints[1 - player]);
        }
        splitPrintBoldCentered(160, 212, line, 0xFF, 0xE6, 0x50, 0xFF);
    }
    switch (sMessage[player]) {
    case ROCKET_MSG_HINT:
        text = rocketText("L  ROCKET", "L  RAKETE", "L  ROQUETTE");
        break;
    case ROCKET_MSG_HIT:
        text = rocketText("HIT!", "TREFFER!", "TOUCHE!");
        break;
    case ROCKET_MSG_DOWN:
        text = rocketText("SHOT DOWN", "ABGESCHOSSEN", "ABATTU");
        break;
    case ROCKET_MSG_OVERTIME:
        text = rocketText("OVERTIME", "VERLAENGERUNG", "PROLONGATION");
        break;
    }
    if (text != NULL) {
        splitPrintBoldCentered(160, split ? (yBase + 88) : 190, text, 0xFF, 0xFF, 0xFF, 0xFF);
    }
}
