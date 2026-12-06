// EU 2-Player Split-Screen PoC (Phase 1-2: Top/Bottom Hang Glider).
//
// Strictly isolated under eu/patches/. When pw64_split_enabled() is 0 (default),
// every patched function runs the unmodified single-player path.

#include "splitscreen.h"
#include "freeplay.h"
#include "freerockets.h"

#include <uv_audio.h>
#include <uv_chan.h>
#include <uv_clocks.h>
#include <uv_controller.h>
#include <uv_dobj.h>
#include <uv_environment.h>
#include <uv_font.h>
#include <uv_geometry.h>
#include <uv_graphics.h>
#include <uv_math.h>
#include <uv_matrix.h>
#include <uv_memory.h>
#include <uv_model.h>
#include <uv_sprite.h>
#include <uv_string.h>
#include <uv_texture.h>
#include <uv_vector.h>

#include "app/balls.h"
#include "app/bonus.h"
#include "app/camera.h"
#include "app/cannonball.h"
#include "app/demo.h"
#include "app/env_sound.h"
#include "app/environment.h"
#include "app/fdr.h"
#include "app/file_menu.h"
#include "app/game.h"
#include "app/gyrocopter.h"
#include "app/hang_glider.h"
#include "app/hover_pads.h"
#include "app/hud.h"
#include "app/jumble_hopper.h"
#include "app/level.h"
#include "app/menu.h"
#include "app/menu_utils.h"
#include "app/pads.h"
#include "app/pilot_select.h"
#include "app/proxanim.h"
#include "app/results.h"
#include "app/rings.h"
#include "app/rocket_belt.h"
#include "app/save.h"
#include "app/skydiving.h"
#include "app/snd.h"
#include "app/spath.h"
#include "app/targets.h"
#include "app/task.h"
#include "app/test_menu.h"
#include "app/text_data.h"
#include "app/title_screen.h"
#include "app/user_paths.h"
#include "app/wind_objects.h"
#include "app/code_51E30.h"
#include "app/code_61A60.h"
#include "app/code_66160.h"
#include "app/code_7C4C0.h"
#include "app/code_7FE00.h"
#include "app/code_9A960.h"
#include "app/code_A6000.h"
#include "app/code_A64C0.h"
#include "app/code_A8C30.h"
#include "app/code_B2900.h"
#include "app/code_D2B10.h"

// ---------------------------------------------------------------------------
//  Shared split-screen runtime state (in patch .bss, 0x80801000+ ext RDRAM)
// ---------------------------------------------------------------------------
s32 gSplitActive = 0;
s32 gSplitRenderPlayer = -1;
s32 gOnlineActive = 0;

// Phase 5: Online multiplayer runtime state
static s32 sOnlineLocalPlayer = 0;   // 0=Host (P1), 1=Guest (P2)
static u32 sOnlineLaunchSeq = 0;     // Host increments on every flight/retry launch
static u32 sOnlineLastLaunchSeq = 0; // Guest tracks last applied Host launchSeq
static u32 sOnlineStateSeq = 0;      // 60 Hz outbound state packet counter
static s32 sOnlineCollMode = SPLIT_COLLISION_BOUNCE;
static u32 sOnlineMenuActionSeq = 0; // Results menu sync
static char sOnlineJoinBuf[8] = { 'A', 'A', 'A', 'A', 'A', 'A', '\0', '\0' };
static s32 sOnlineJoinInit = 0;

// Phase 4 (designed flat & POD-serializable for Phase 5 Online Multiplayer sync)
#define SPLIT_STATUS_ACTIVE     0
#define SPLIT_STATUS_LANDED_OK  1
#define SPLIT_STATUS_LANDED_OUT 2
#define SPLIT_STATUS_CRASHED    3
#define SPLIT_STATUS_WATER      4
#define SPLIT_STATUS_TIMEOUT    5

typedef struct {
    u16 pilot;
    u8 veh;
    u8 cls;
    u8 test;
    u8 status;
    u8 ringsCleared;
    u8 ballsPopped;
    u8 targetsHit;
    u8 finished;
    s16 ringPts;
    s16 ballPts;
    s16 targetPts;
    s16 hoverPts;
    s16 skyPts;
    s16 impactPts;
    s16 accuracyPts;
    s16 timePts;
    s16 altPts;
    s16 penaltyPts;
    s16 cannonPts[4];
    s16 cannonTotal;
    s16 totalScore;
    f32 flightTime;
} SplitPlayerStats;

static SplitPlayerStats sSplitStats[2];
static u16 sSplitPilot[2] = { PILOT_LARK, PILOT_GOOSE };
static s32 sSplitPilotInitialized = 0;
static s32 sSplitPilotPickStep = -1;
static s32 sSplitResultsPending = 0;

static u8 sPlayerDone[2];
static s32 sSkyBelowLoaded = 0;
static f32 sCannonLandTimer = 0.0f;
static Vec3F sSplitPlayerPos[2];
static s32 sSplitPlayerValid[2];
static f32 sSplitCollCooldown = 0.0f;
static u8 sP2VehicleData[0x740] __attribute__((aligned(16)));
static Camera sP2Camera __attribute__((aligned(16)));
static Unk80364210 sP2Results __attribute__((aligned(16)));

// Enlarged double-buffered matrix stack & split-screen sub-display-list in
// extended RDRAM so two full 3D views + two HUDs never overflow N64 static pools.
#define SPLIT_NUM_MATRICES 2048
#define SPLIT_DL_COMMANDS 16384
#define SPLIT_SPRITE_SLOTS 64
#define SPLIT_SPRITE_DL_LEN 48
static Mtx sSplitMstack[2][SPLIT_NUM_MATRICES] __attribute__((aligned(16)));
static Gfx sSplitDL[2][SPLIT_DL_COMMANDS] __attribute__((aligned(16)));
static Gfx sSplitSprtDL[2][SPLIT_SPRITE_SLOTS][SPLIT_SPRITE_DL_LEN] __attribute__((aligned(16)));
static s32 sSplitSprtFrame = -1;
static s32 sSplitSprtIdx = 0;

// ---------------------------------------------------------------------------
//  External EU game globals (resolved via eu/recomp/eu_data_syms.toml)
// ---------------------------------------------------------------------------
extern s16 gGfxMstackIdx;
extern u16 gGfxFbIndex;
extern s32 gGfxFrameCount;
extern u32 gGfxStateStackData;
extern u32 gGfxBoundTexture;
extern Gfx* gGfxDisplayListHead;

extern ControllerInfo gControllerInfo[UV_MAX_CONTROLLERS];
extern UserEventCallbackInfo D_8025BF00[30];
extern SystemEventCallbackInfo D_8025C3F0[5];

extern Unk80362690* D_80362690;
extern Unk80362690 D_80362698;
extern u8 D_80362748[1][0x740];
extern Camera D_80362E88[1];
extern Unk80364210 D_80364210[1];
extern HangGliderData* D_803676F0;
extern GyrocopterData* D_803676F4;
extern RocketBeltData* D_803676F8;
extern CannonballData* D_803676FC;
extern SkyDivingData* D_80367700;
extern BirdmanData* D_80367704;
extern JumbleHopperData* D_80367708;
extern s32 D_8036770C;
extern s32 D_8034F160;
extern s32 D_8034F164;
extern f32 D_8034F850;
extern f32 D_8034F854;
extern u8 D_8037DC84;
extern HUDState sHudState;
extern u8 D_80359A84;
extern s32 D_80359A88[4];
extern s32 D_80359A98[4];
extern s32 D_80359AA8;
extern s32 D_80359AAC;
extern s32 D_80371960;
extern Unk80371970 D_80371970[4];
extern Unk80367868 D_80367868;
extern u8 D_8034EDC0;
extern f32 D_8034EF74;
extern f32 D_8034EF78;

// Verified EU text IDs (from eu/thermic64.eu.elf; differ from US text_data.h)
#define EU_TEXT_START     0x00B0
#define EU_TEXT_LAND_NOW  0x0148
#define EU_TEXT_CANON_1   0x014F
#define EU_TEXT_CANON_2   0x0024
#define EU_TEXT_CANON_3   0x00D2
#define EU_TEXT_C_MISS    0x00A4
#define EU_TEXT_C_POINTS  0x01B9
#define EU_TEXT_C_PERFECT 0x00B2
#define EU_TEXT_PILOT_SEL 0x0198
#define EU_TEXT_LARK      0x0019
#define EU_TEXT_KIWI      0x0183
#define EU_TEXT_GOOSE     0x012B
#define EU_TEXT_IBIS      0x00D1
#define EU_TEXT_HAWK      0x003C
#define EU_TEXT_ROBIN     0x0094

// Helpers declared in game.c / pause / gyrocopter / hud / snd / cannonball / level / results
void func_802EBBC8(Unk80362690* arg0);
s32 func_8032CF28(Unk80362690* arg0);
void func_8032CC44(Unk80362690* arg0);
void func_8032D51C(s32 arg0);
void func_8033E3A8(s32 arg0);
void func_802F50CC(GyrocopterData* arg0);
s32 cannonEndAllTgts(CannonballData* cbData);
void levelComputeAppend(u8 pilot, u8 veh);
s32 func_802FB308(JumbleHopperData* arg0);
void func_802F041C(HangGliderData* arg0);
void func_802F764C(GyrocopterData* arg0);
void func_80325E1C(RocketBeltData* arg0);
void bird_802CD0F8(BirdmanData* arg0);
void func_802EEB00(HangGliderData* arg0, u8 arg1);
void func_802F56B4(GyrocopterData* arg0, u8 arg1);
void func_803273C8(RocketBeltData* arg0, u8 arg1);
void hud_8031A378(void);
void hudDrawRect(s32 x, s32 y, s32 width, s32 height, s32 penWidth, u8 r, u8 g, u8 b, u8 a);
void hudDrawRadar(s32 x, s32 y, f32 xOff, f32 yOff, f32 heading, f32 pitch, HUDRadar* radar);
void hudDrawAimReticle(s32 x, s32 y, s32 flag);
void hudSeaLevel(s32 x, s32 y, s32 alt);
void hudDrawAltimeter(s32 x, s32 y, s32 altitude);
void hudDrawSpeed(s32 x, s32 y, s32 speed, s32 highlightLowSpeed);

// ---------------------------------------------------------------------------
//  1. Enlarged matrix stack (350 -> 2048 matrices per framebuffer)
// ---------------------------------------------------------------------------
RECOMP_PATCH void uvGfxMstackPushF(Mtx4F* src) {
    gGfxMstackIdx++;
    if (gGfxMstackIdx >= SPLIT_NUM_MATRICES) {
        _uvDebugPrintf("gfx : too many double buffered matrices [%d]\n", gGfxMstackIdx);
        gGfxMstackIdx--;
        return;
    }
    uvMat4CopyF2L(&sSplitMstack[gGfxFbIndex][gGfxMstackIdx], src);
}

RECOMP_PATCH void uvGfxMstackPushL(Mtx src) {
    gGfxMstackIdx++;
    if (gGfxMstackIdx >= SPLIT_NUM_MATRICES) {
        _uvDebugPrintf("gfx : too many double buffered matrices [%d]\n", gGfxMstackIdx);
        gGfxMstackIdx--;
        return;
    }
    uvMat4CopyL(&sSplitMstack[gGfxFbIndex][gGfxMstackIdx], src);
}

RECOMP_PATCH Mtx* uvGfxMstackTop(void) {
    return &sSplitMstack[gGfxFbIndex][gGfxMstackIdx];
}

// Per-draw sprite display-list ring buffer during split-screen so P2's HUD
// sprites (Speed/Timer/SeaLevel/Radar) never overwrite P1's sprite DLs.
RECOMP_PATCH void uvSprtDisplayList(uvSprite_t* sprite) {
    Gfx* dlist;
    f32 temp_fv0;
    f32 temp_fv1;
    Sprite* sp = &sprite->sprite;

    if (gSplitActive && gSplitRenderPlayer >= 0) {
        if (sSplitSprtFrame != gGfxFrameCount) {
            sSplitSprtFrame = gGfxFrameCount;
            sSplitSprtIdx = 0;
        }
        if (sSplitSprtIdx < SPLIT_SPRITE_SLOTS) {
            sp->rsp_dl = sSplitSprtDL[gGfxFbIndex][sSplitSprtIdx++];
        } else {
            sp->rsp_dl = sprite->dlist[gGfxFbIndex];
        }
    } else {
        sp->rsp_dl = sprite->dlist[gGfxFbIndex];
    }
    sp->rsp_dl_next = sp->rsp_dl;

    if (sprite->textureId != 0xFFFF) {
        temp_fv0 = (f32)sprite->width / gGfxUnkPtrs->textures[sprite->textureId]->width;
        temp_fv1 = (f32)sprite->height / gGfxUnkPtrs->textures[sprite->textureId]->height;
        spScale(sp, temp_fv0, temp_fv1);
    } else {
        spScale(sp, 1.0f, 1.0f);
    }
    sp->red = sprite->red;
    sp->green = sprite->green;
    sp->blue = sprite->blue;
    sp->alpha = sprite->alpha;
    spMove(sp, sprite->xpos, (s16)(SCREEN_HEIGHT - sprite->ypos));
    dlist = spDraw(sp);
    if (dlist != NULL) {
        gSPDisplayList(gGfxDisplayListHead++, dlist);
    }
    gGfxStateStackData = (gGfxStateStackData & ~GFX_STATE_TEXTURE_MASK) | 0xFFE;
    gGfxBoundTexture = 0xFFE;
}

// ---------------------------------------------------------------------------
//  2. Fix decomp off-by-one bug in uvEventRemoveCb when callback list is full
// ---------------------------------------------------------------------------
RECOMP_PATCH void uvEventRemoveCb(EventCallbackInfo arg0, ...) {
    SystemEventCallbackInfo* var_a3;
    UserEventCallbackInfo* var_a1;
    s32 i;
    s32 j;
    s32 temp_v0;
    __builtin_va_list args;

    __builtin_va_start(args, arg0);

    while (TRUE) {
        temp_v0 = __builtin_va_arg(args, s32);
        if (temp_v0 == 0x24) {
            break;
        }
        if (temp_v0 >= 0x24) {
            _uvDebugPrintf("removing callback to unknown event\n");
            return;
        }

        if (temp_v0 < 5) {
            var_a3 = &D_8025C3F0[temp_v0];
            for (i = 0; i < var_a3->count; i++) {
                if ((arg0.cb == var_a3->unk0[i].cb) && (arg0.arg == var_a3->unk0[i].arg)) {
                    for (j = i; j < var_a3->count - 1; j++) {
                        var_a3->unk0[j].cb = var_a3->unk0[j + 1].cb;
                        var_a3->unk0[j].arg = var_a3->unk0[j + 1].arg;
                    }
                    var_a3->count--;
                    var_a3->unk0[var_a3->count].cb = NULL;
                    var_a3->unk0[var_a3->count].arg = NULL;
                    i--;
                }
            }
        } else {
            var_a1 = &D_8025BF00[temp_v0];
            for (i = 0; i < var_a1->count; i++) {
                if ((arg0.cb == var_a1->unk0[i].cb) && (arg0.arg == var_a1->unk0[i].arg)) {
                    for (j = i; j < var_a1->count - 1; j++) {
                        var_a1->unk0[j].cb = var_a1->unk0[j + 1].cb;
                        var_a1->unk0[j].arg = var_a1->unk0[j + 1].arg;
                    }
                    var_a1->count--;
                    var_a1->unk0[var_a1->count].cb = NULL;
                    var_a1->unk0[var_a1->count].arg = NULL;
                    i--;
                }
            }
        }
    }
}

// ---------------------------------------------------------------------------
//  3. Controller routing: pad 0 maps to active player during split-screen
//     and accepts Pad 1 (with Pad 0 fallback) while P2 picks their pilot.
// ---------------------------------------------------------------------------
static s32 splitPadIndex(s32 idx) {
    if (gOnlineActive && idx == 0) {
        return 0;
    }
    if (gSplitActive && idx == 0) {
        return pw64_active_player();
    }
    return idx;
}

RECOMP_PATCH f32 uvControllerGetStick(s32 contIdx, s32 axis) {
    if (sSplitPilotPickStep == 1 && contIdx == 0 && pw64_online_mode() == ONLINE_ROLE_OFFLINE) {
        f32 p2 = gControllerInfo[1].stickAxes[axis];
        if (p2 > 0.1f || p2 < -0.1f) {
            return p2;
        }
        return gControllerInfo[0].stickAxes[axis];
    }
    return gControllerInfo[splitPadIndex(contIdx)].stickAxes[axis];
}

RECOMP_PATCH s32 uvControllerButtonCheck(s32 idx, s32 mask) {
    if (sSplitPilotPickStep == 1 && idx == 0 && pw64_online_mode() == ONLINE_ROLE_OFFLINE) {
        if ((gControllerInfo[1].button | gControllerInfo[0].button) & mask) {
            return 1;
        }
        return 0;
    }
    if (gControllerInfo[splitPadIndex(idx)].button & mask) {
        return 1;
    }
    return 0;
}

RECOMP_PATCH s32 uvControllerGetButton(s32 idx) {
    if (sSplitPilotPickStep == 1 && idx == 0 && pw64_online_mode() == ONLINE_ROLE_OFFLINE) {
        return gControllerInfo[1].button | gControllerInfo[0].button;
    }
    return gControllerInfo[splitPadIndex(idx)].button;
}

RECOMP_PATCH s32 uvControllerButtonPress(s32 idx, s32 button) {
    if (sSplitPilotPickStep == 1 && idx == 0 && pw64_online_mode() == ONLINE_ROLE_OFFLINE) {
        if (((gControllerInfo[1].button & button) && !(gControllerInfo[1].prevButton & button)) ||
            ((gControllerInfo[0].button & button) && !(gControllerInfo[0].prevButton & button))) {
            return 1;
        }
        return 0;
    }
    {
        s32 p = splitPadIndex(idx);
        if ((gControllerInfo[p].button & button) && !(gControllerInfo[p].prevButton & button)) {
            return 1;
        }
    }
    return 0;
}

RECOMP_PATCH s32 uvControllerButtonRelease(s32 idx, s32 button) {
    if (sSplitPilotPickStep == 1 && idx == 0 && pw64_online_mode() == ONLINE_ROLE_OFFLINE) {
        if ((!(gControllerInfo[1].button & button) && (gControllerInfo[1].prevButton & button)) ||
            (!(gControllerInfo[0].button & button) && (gControllerInfo[0].prevButton & button))) {
            return 1;
        }
        return 0;
    }
    {
        s32 p = splitPadIndex(idx);
        if (!(gControllerInfo[p].button & button) && (gControllerInfo[p].prevButton & button)) {
            return 1;
        }
    }
    return 0;
}

// ---------------------------------------------------------------------------
//  4. func_802EDDEC: use unkC[].vehicleData instead of hardcoded D_80362748[]
// ---------------------------------------------------------------------------
RECOMP_PATCH void func_802EDDEC(Mtx4F* arg0) {
    Mtx4F* sp54;
    Vec3F* sp50;
    u16 sp4E;
    u16 i;
    Vec3F sp40;
    Unk80362690_Unk0* slot = &D_80362690->unkC[D_80362690->unk9C];

    switch (slot->veh) {
    case VEHICLE_HANG_GLIDER:
        D_803676F0 = (HangGliderData*)slot->vehicleData;
        sp54 = &D_803676F0->unk10;
        sp50 = &D_803676F0->unk308;
        sp4E = D_803676F0->objId;
        break;
    case VEHICLE_GYROCOPTER:
        D_803676F4 = (GyrocopterData*)slot->vehicleData;
        sp54 = &D_803676F4->unk10;
        sp50 = &D_803676F4->unk668;
        sp4E = D_803676F4->objId;
        for (i = 0; i < 4; i++) {
            sp40.x = D_803676F4->unk5EC[i].x;
            sp40.y = D_803676F4->unk5EC[i].y;
            sp40.z = 0.0f;
            uvMat4LocalToWorld(arg0, &D_803676F4->unk3B0[i].unk0, &sp40);
        }
        break;
    case VEHICLE_ROCKET_BELT:
        D_803676F8 = (RocketBeltData*)slot->vehicleData;
        sp54 = &D_803676F8->unk10;
        sp50 = &D_803676F8->unk374;
        sp4E = D_803676F8->objId;
        break;
    case VEHICLE_CANNONBALL:
        D_803676FC = (CannonballData*)slot->vehicleData;
        sp54 = &D_803676FC->unk14;
        sp50 = &D_803676FC->unk294;
        sp4E = D_803676FC->objId;
        break;
    case VEHICLE_SKY_DIVING:
        D_80367700 = (SkyDivingData*)slot->vehicleData;
        sp54 = &D_80367700->unk10;
        sp50 = &D_80367700->unk230;
        sp4E = D_80367700->objId;
        break;
    case VEHICLE_JUMBLE_HOPPER:
        D_80367708 = (JumbleHopperData*)slot->vehicleData;
        sp54 = &D_80367708->unk74;
        sp50 = &D_80367708->unk670;
        sp4E = D_80367708->objId;
        break;
    case VEHICLE_BIRDMAN:
        D_80367704 = (BirdmanData*)slot->vehicleData;
        sp54 = &D_80367704->unk10;
        sp50 = &D_80367704->unk400;
        sp4E = D_80367704->objId;
        break;
    default:
        return;
    }
    uvMat4Copy(sp54, arg0);
    sp50->x = arg0->m[3][0];
    sp50->y = arg0->m[3][1];
    sp50->z = arg0->m[3][2];
    uvDobjPosm(sp4E, 0, sp54);
    camera_802D4ECC(slot->unk70, arg0);
}

// ---------------------------------------------------------------------------
//  5. Viewport & Frustum helpers for Top/Bottom Split-Screen
// ---------------------------------------------------------------------------
static void applySplitViewport(Camera* cam, s32 player) {
    s16 y0 = (player == 0) ? SPLIT_P1_Y0 : SPLIT_P2_Y0;
    s16 y1 = (player == 0) ? SPLIT_P1_Y1 : SPLIT_P2_Y1;
    // RT64 only auto-widens full-screen 320x240 3D passes; for half-height
    // 320x119 passes stretched across a widescreen display, widen clipX by
    // pw64_widescreen_factor() so 3D proportions stay exact 1:1 on 4:3/16:10/16:9.
    f32 widen = pw64_widescreen_factor();
    f32 halfY = 0.4906542f * ((f32)SPLIT_HALF_H / (f32)SCREEN_WIDTH);
    f32 fovScale = 1.15f;

    cam->viewX0 = 0;
    cam->viewX1 = SCREEN_WIDTH;
    cam->viewY0 = y0;
    cam->viewY1 = y1;
    cam->aspect = ((f32)SCREEN_WIDTH / (f32)SPLIT_HALF_H) * widen;
    cam->clipX0 = -0.4906542f * widen * fovScale;
    cam->clipX1 =  0.4906542f * widen * fovScale;
    cam->clipY0 = -halfY * fovScale;
    cam->clipY1 =  halfY * fovScale;
    uvChan_80204D94(cam->unk22C, 0, SCREEN_WIDTH, y0, y1);
    cam->unk20 = 0.0f; // force camera_802D45C4 to rebuild frustum
    camera_802D45C4(cam, 1.0f);
}

static void restoreFullViewport(Camera* cam) {
    cam->viewX0 = SUBSCREEN_X0;
    cam->viewX1 = SUBSCREEN_X1;
    cam->viewY0 = SUBSCREEN_Y0;
    cam->viewY1 = SUBSCREEN_Y1;
    cam->aspect = (f32)(SUBSCREEN_X1 - SUBSCREEN_X0) / (f32)(SUBSCREEN_Y1 - SUBSCREEN_Y0);
    cam->clipX0 = -0.4906542f;
    cam->clipX1 = 0.4906542f;
    cam->clipY0 = -0.35f;
    cam->clipY1 = 0.35f;
    uvChan_80204D94(cam->unk22C, SUBSCREEN_X0, SUBSCREEN_X1, SUBSCREEN_Y0, SUBSCREEN_Y1);
    cam->unk20 = 0.0f;
    camera_802D45C4(cam, 1.0f);
}

static s32 isSplitSupportedVehicle(u8 veh) {
    return (veh == VEHICLE_HANG_GLIDER) ||
           (veh == VEHICLE_ROCKET_BELT) ||
           (veh == VEHICLE_GYROCOPTER) ||
           (veh == VEHICLE_SKY_DIVING) ||
           (veh == VEHICLE_BIRDMAN) ||
           (veh == VEHICLE_JUMBLE_HOPPER);
}

static void splitEnsurePilots(u16 fallbackP1Pilot) {
    if (!sSplitPilotInitialized) {
        sSplitPilot[0] = (fallbackP1Pilot < PILOT_COUNT) ? fallbackP1Pilot : PILOT_LARK;
        sSplitPilot[1] = (u16)((sSplitPilot[0] + 1) % PILOT_COUNT);
        sSplitPilotInitialized = 1;
    } else {
        if (sSplitPilot[0] >= PILOT_COUNT) {
            sSplitPilot[0] = PILOT_LARK;
        }
        if (sSplitPilot[1] >= PILOT_COUNT) {
            sSplitPilot[1] = (u16)((sSplitPilot[0] + 1) % PILOT_COUNT);
        }
    }
}

static void splitResetStats(u8 veh, u8 cls, u8 test) {
    s32 p;
    uvMemSet(sSplitStats, 0, sizeof(sSplitStats));
    for (p = 0; p < 2; p++) {
        sSplitStats[p].pilot = sSplitPilot[p];
        sSplitStats[p].veh = veh;
        sSplitStats[p].cls = cls;
        sSplitStats[p].test = test;
        sSplitStats[p].status = SPLIT_STATUS_ACTIVE;
    }
    sSplitResultsPending = 0;
}

void splitSetOnlineCollisionMode(s32 mode) {
    sOnlineCollMode = mode;
}

static void splitSyncOnlineLaunch(Unk80362690_Unk0* slot) {
    OnlineLobbyInfo loc;
    OnlineLobbyInfo rem;
    s32 role = pw64_online_mode();
    if (role == ONLINE_ROLE_OFFLINE) {
        return;
    }
    uvMemSet(&loc, 0, sizeof(loc));
    uvMemSet(&rem, 0, sizeof(rem));
    if (role == ONLINE_ROLE_HOST) {
        sOnlineLaunchSeq++;
        sOnlineCollMode = pw64_split_collision_mode();
        loc.phase = 2;
        loc.launchSeq = sOnlineLaunchSeq;
        loc.pilot = sSplitPilot[0];
        loc.veh = slot->veh;
        loc.cls = slot->cls;
        loc.test = slot->test;
        loc.collMode = (u32)sOnlineCollMode;
        if (pw64_online_sync_lobby(&loc, &rem) && rem.pilot < PILOT_COUNT) {
            sSplitPilot[1] = (u16)rem.pilot;
        }
        // Pump once more immediately so UDP packet leaves before levelLoad
        pw64_online_sync_lobby(&loc, &rem);
    } else {
        loc.phase = 3;
        loc.launchSeq = sOnlineLastLaunchSeq;
        loc.pilot = sSplitPilot[1];
        loc.veh = slot->veh;
        loc.cls = slot->cls;
        loc.test = slot->test;
        loc.collMode = (u32)sOnlineCollMode;
        if (pw64_online_sync_lobby(&loc, &rem) && rem.pilot < PILOT_COUNT) {
            sSplitPilot[0] = (u16)rem.pilot;
        }
    }
}

// ---------------------------------------------------------------------------
//  6. gameUpdateStateTestSetup (2P Split-Screen + 2P Online Fullscreen + 1P)
// ---------------------------------------------------------------------------
RECOMP_PATCH s32 gameUpdateStateTestSetup(Unk80362690* arg0) {
    Unk80362690_Unk0* temp_s0;
    f32 sp28;
    s32 wantSplit;
    s32 onlineRole;

    temp_s0 = &arg0->unkC[arg0->unk9C];
    sp28 = 1.0f;
    gSplitActive = 0;
    pw64_split_pads(0);
    gOnlineActive = 0;
    gSplitRenderPlayer = -1;
    sSplitResultsPending = 0;
    sPlayerDone[0] = 0;
    sPlayerDone[1] = 0;
    sSkyBelowLoaded = 0;
    sCannonLandTimer = 0.0f;

    uvGfxBegin();
    uvGfxClearScreen(0x00, 0x00, 0x00, 0xFF);
    uvGfxEnd();
    uvGfxBegin();
    uvGfxClearScreen(0x00, 0x00, 0x00, 0xFF);
    uvGfxEnd();

    temp_s0->smokeId = -1;
    temp_s0->unk7B = 0;
    if (temp_s0->veh == VEHICLE_CANNONBALL) {
        D_803676FC = (CannonballData*)temp_s0->vehicleData;
        return cannonLoad802D77D8(arg0, D_803676FC);
    }
    if (arg0->unkA2 == 0) {
        envSoundInit();
        sndSetMusicState(MUS_STATE_STOP_SEQ);
    }
    hud_8031A2CC();
    hudText_8031D8E0(-1, 0.0f, 0.0f);
    hudWarningText(-1, 0.0f, 0.0f);
    hud_8031DAA8(0, 0.0f);
    proxAnimDispatchInit();
    if (gFreePlayActive) {
        freeplayInitTask(arg0, temp_s0);
    } else {
        taskInitTest(temp_s0->cls, temp_s0->veh, temp_s0->test, &arg0->map, &arg0->terraId, &arg0->envId);
    }

    onlineRole = pw64_online_mode();
    wantSplit = ((onlineRole != ONLINE_ROLE_OFFLINE) || pw64_split_enabled()) &&
                !arg0->unkA4 && (arg0->unkA2 == 0) && isSplitSupportedVehicle(temp_s0->veh);
    if (gFreePlayActive) {
        wantSplit = (freeplayPlayers() == 2);
    }
    if (wantSplit) {
        u8 veh2 = temp_s0->veh; // free play: the players choose their own

        splitEnsurePilots(temp_s0->pilot);
        // Free play has agreed on everything in its selection screen.
        if (onlineRole != ONLINE_ROLE_OFFLINE && !gFreePlayActive) {
            splitSyncOnlineLaunch(temp_s0);
        }
        if (gFreePlayActive) {
            sSplitPilot[0] = freeplayPilot(0);
            sSplitPilot[1] = freeplayPilot(1);
            veh2 = freeplayVehicle(1);
        }
        temp_s0->pilot = sSplitPilot[0];
        levelLoad(arg0->map, (u8)sSplitPilot[0], temp_s0->veh, TRUE);
        // What levelLoad() only loads for the first player's vehicle.
        if (((veh2 == VEHICLE_HANG_GLIDER) || (veh2 == VEHICLE_BIRDMAN)) &&
            (temp_s0->veh != VEHICLE_HANG_GLIDER) && (temp_s0->veh != VEHICLE_BIRDMAN)) {
            uvLevelAppend(0x1B);
        }
        if ((sSplitPilot[1] != sSplitPilot[0]) || (veh2 != temp_s0->veh)) {
            levelComputeAppend((u8)sSplitPilot[1], veh2);
        }
        splitResetStats(temp_s0->veh, temp_s0->cls, temp_s0->test);
    } else {
        levelLoad(arg0->map, temp_s0->pilot, temp_s0->veh, TRUE);
    }

    uvChanTerra(temp_s0->unk70->unk22C, arg0->terraId);
    uvEnvFunc(arg0->envId, 0, env_802E0CF0);
    arg0->unkA0 = 1;
    taskLoad();
    if (gFreePlayActive) {
        freeplayAfterTaskLoad(arg0);
    }
    windObjLoad();

    if (wantSplit) {
        Mtx4F p2Start;
        Mtx4F* startMat = NULL;
        f32 p2OffsetX = 6.0f;
        u16 bgmId = BGM_HANG_GLIDER;
        u16 savedTerraId = arg0->terraId;
        u8 veh = temp_s0->veh;
        u16 firstBgm = BGM_HANG_GLIDER;
        f32 firstBlend = 0.0f;
        s32 p;

        // Snapshot clean pre-vehicle globals into both player slots.
        pw64_players_sync();

        for (p = 0; p < 2; p++) {
            pw64_player_switch(p);
            temp_s0 = &arg0->unkC[0];
            temp_s0->pilot = sSplitPilot[p];
            if (p == 0) {
                temp_s0->vehicleData = D_80362748[0];
                temp_s0->unk70 = &D_80362E88[0];
                temp_s0->unk74 = &D_80364210[0];
            } else {
                temp_s0->vehicleData = sP2VehicleData;
                temp_s0->unk70 = &sP2Camera;
                temp_s0->unk74 = &sP2Results;
            }
            if (gFreePlayActive) {
                arg0->terraId = savedTerraId; // a sky diver before changes it
                freeplayPlayerSetup(temp_s0, p);
            }
            func_8034B5E0((u8)p, temp_s0->unk70);
            uvChanTerra((u8)p, savedTerraId);
            uvChanEnv((u8)p, arg0->envId);

            // Keep contIdx = 0 for both players so D_80362690->unkC[contIdx] never overflows!
            // Pad routing maps contIdx 0 -> pw64_active_player() while gSplitActive == 1.
            switch (temp_s0->veh) {
            case VEHICLE_HANG_GLIDER:
                D_803676F0 = (HangGliderData*)temp_s0->vehicleData;
                hangGliderLoadLevel(0, temp_s0->pilot, D_803676F0, temp_s0->unk70);
                hangGliderEnterLeave(D_803676F0);
                func_802CAA90(D_803676F0->objId);
                startMat = &D_803676F0->unk10;
                p2OffsetX = 10.0f;
                bgmId = BGM_HANG_GLIDER;
                sp28 = 0.5f;
                break;
            case VEHICLE_GYROCOPTER:
                D_803676F4 = (GyrocopterData*)temp_s0->vehicleData;
                gyrocopterLoadLevel(0, temp_s0->pilot, D_803676F4, temp_s0->unk70);
                gyrocopterEnterLeave(D_803676F4);
                startMat = &D_803676F4->unk10;
                p2OffsetX = 5.5f;
                bgmId = BGM_GYROCOPTER;
                sp28 = 1.0f;
                break;
            case VEHICLE_ROCKET_BELT:
                D_803676F8 = (RocketBeltData*)temp_s0->vehicleData;
                rocketBeltLoadLevel(0, temp_s0->pilot, D_803676F8, temp_s0->unk70);
                rocketBeltEnterLeave(D_803676F8);
                startMat = &D_803676F8->unk10;
                p2OffsetX = 3.0f;
                bgmId = BGM_ROCKET_BELT;
                sp28 = 0.5f;
                break;
            case VEHICLE_SKY_DIVING:
                arg0->terraId = savedTerraId;
                D_80367700 = (SkyDivingData*)temp_s0->vehicleData;
                skydivingLoadLevel(0, temp_s0->pilot, D_80367700, temp_s0->unk70);
                skydivingEnterLeave(D_80367700);
                startMat = &D_80367700->unk10;
                p2OffsetX = 6.0f;
                bgmId = BGM_SKYDIVING;
                sp28 = 0.5f;
                break;
            case VEHICLE_BIRDMAN:
                D_80367704 = (BirdmanData*)temp_s0->vehicleData;
                birdLoadLevel(0, temp_s0->pilot, D_80367704, temp_s0->unk70);
                birdEnterLeave(D_80367704);
                startMat = &D_80367704->unk10;
                p2OffsetX = 8.0f;
                bgmId = BGM_BIRDMAN;
                sp28 = 1.0f;
                break;
            case VEHICLE_JUMBLE_HOPPER:
                D_80367708 = (JumbleHopperData*)temp_s0->vehicleData;
                jumbleHopperLoadLevel(0, temp_s0->pilot, D_80367708, temp_s0->unk70);
                jumbleHopperEnterLeave(D_80367708);
                startMat = &D_80367708->unk74;
                p2OffsetX = 3.0f;
                bgmId = BGM_JUMBLE_HOPPER;
                sp28 = 0.5f;
                break;
            }
            applySplitViewport(temp_s0->unk70, p);

            if (p == 0) {
                firstBgm = bgmId;
                firstBlend = sp28;
            }

            if (gFreePlayActive) {
                // The vehicles must not touch at the start (their collision radii
                // add up to 3.2 up to 6.4): more room for the small ones.
                switch (temp_s0->veh) {
                case VEHICLE_ROCKET_BELT:
                case VEHICLE_JUMBLE_HOPPER:
                    if (p2OffsetX < 5.0f) {
                        p2OffsetX = 5.0f;
                    }
                    break;
                case VEHICLE_GYROCOPTER:
                    if (p2OffsetX < 8.0f) {
                        p2OffsetX = 8.0f;
                    }
                    break;
                }
            }

            if (p == 1 && startMat != NULL && (!gFreePlayActive || freeplayStartsClose())) {
                uvMat4Copy(&p2Start, startMat);
                uvMat4LocalTranslate(&p2Start, p2OffsetX, 0.0f, 0.0f);
                func_802EDDEC(&p2Start);
            }

            if (startMat != NULL) {
                func_802EDD9C(temp_s0, startMat);
            }
            hudInit();
            camera_802D4DE8(temp_s0->unk70, 0);
            hudText_8031D8E0(EU_TEXT_START, 1.5f, 8.0f);
            func_8032B508(temp_s0->unk74);
        }
        // Music and fade-in follow the first player's vehicle.
        bgmId = firstBgm;
        sp28 = firstBlend;
        if (gFreePlayActive) {
            arg0->terraId = savedTerraId;
        }

        if (onlineRole != ONLINE_ROLE_OFFLINE) {
            sOnlineLocalPlayer = (onlineRole == ONLINE_ROLE_HOST) ? 0 : 1;
            gOnlineActive = 1;
            gSplitActive = 1;
            gSplitRenderPlayer = -1;
            // Fullscreen 16:9 viewport for local player; remote camera channel disabled
            uvChan_80204A8C((u8)(1 - sOnlineLocalPlayer), 0);
            pw64_player_switch(sOnlineLocalPlayer);
            uvChan_80204A8C((u8)sOnlineLocalPlayer, 3);
            restoreFullViewport(arg0->unkC[0].unk70);
        } else {
            pw64_player_switch(0);
            gOnlineActive = 0;
            gSplitActive = 1;
            pw64_split_pads(1); // two players on this machine
        }
        sndSetMusic(bgmId);
        arg0->unkA1 = 0;
        func_80313E0C(0.0f);
        sSplitPlayerValid[0] = 0;
        sSplitPlayerValid[1] = 0;
        sSplitCollCooldown = 0.0f;
        fdrSetBlen(sp28);
        fdr_802E68B0(1);
        sndSetMusicState(MUS_STATE_PLAY_SEQ);
        func_8033FCD0(veh);
        uvEventPost(0xB, 0);
        if (gFreePlayActive) {
            freeplaySplitReady(arg0);
            if (gOnlineActive) {
                sSplitCollCooldown = 2.0f; // also swallows events of an earlier flight
            }
        }
        return GAME_STATE_TEST_UPDATE;
    }

    // ---- Original single-player path ----
    if (arg0->unkA2 == 0) {
        func_8034B5E0(temp_s0->unk70->unk22C, temp_s0->unk70);
    } else {
        D_8034F160 = -1;
    }
    switch (temp_s0->veh) {
    case VEHICLE_HANG_GLIDER:
        D_803676F0 = (HangGliderData*)temp_s0->vehicleData;
        hangGliderLoadLevel(arg0->unk9C, temp_s0->pilot, D_803676F0, temp_s0->unk70);
        hangGliderEnterLeave(D_803676F0);
        func_802EDD9C(temp_s0, &D_803676F0->unk10);
        if ((arg0->state != GAME_STATE_DEMO_PILOT) && (arg0->unkA2 == 0)) {
            sndSetMusic(BGM_HANG_GLIDER);
        }
        sp28 = 0.5f;
        break;
    case VEHICLE_GYROCOPTER:
        D_803676F4 = (GyrocopterData*)temp_s0->vehicleData;
        gyrocopterLoadLevel(arg0->unk9C, temp_s0->pilot, D_803676F4, temp_s0->unk70);
        gyrocopterEnterLeave(D_803676F4);
        func_802EDD9C(temp_s0, &D_803676F4->unk10);
        if ((arg0->state != GAME_STATE_DEMO_PILOT) && (arg0->unkA2 == 0)) {
            sndSetMusic(BGM_GYROCOPTER);
        }
        break;
    case VEHICLE_ROCKET_BELT:
        D_803676F8 = (RocketBeltData*)temp_s0->vehicleData;
        rocketBeltLoadLevel(arg0->unk9C, temp_s0->pilot, D_803676F8, temp_s0->unk70);
        rocketBeltEnterLeave(D_803676F8);
        func_802EDD9C(temp_s0, &D_803676F8->unk10);
        if ((arg0->state != GAME_STATE_DEMO_PILOT) && (arg0->unkA2 == 0)) {
            sndSetMusic(BGM_ROCKET_BELT);
        }
        sp28 = 0.5f;
        break;
    case VEHICLE_SKY_DIVING:
        D_80367700 = (SkyDivingData*)temp_s0->vehicleData;
        skydivingLoadLevel(arg0->unk9C, temp_s0->pilot, D_80367700, temp_s0->unk70);
        skydivingEnterLeave(D_80367700);
        func_802EDD9C(temp_s0, &D_80367700->unk10);
        if ((arg0->state != GAME_STATE_DEMO_PILOT) && (arg0->unkA2 == 0)) {
            sndSetMusic(BGM_SKYDIVING);
        }
        sp28 = 0.5f;
        break;
    case VEHICLE_JUMBLE_HOPPER:
        D_80367708 = (JumbleHopperData*)temp_s0->vehicleData;
        jumbleHopperLoadLevel(arg0->unk9C, temp_s0->pilot, D_80367708, temp_s0->unk70);
        jumbleHopperEnterLeave(D_80367708);
        func_802EDD9C(temp_s0, &D_80367708->unk74);
        if ((arg0->state != GAME_STATE_DEMO_PILOT) && (arg0->unkA2 == 0)) {
            sndSetMusic(BGM_JUMBLE_HOPPER);
        }
        sp28 = 0.5f;
        break;
    case VEHICLE_BIRDMAN:
        D_80367704 = (BirdmanData*)temp_s0->vehicleData;
        birdLoadLevel(arg0->unk9C, temp_s0->pilot, D_80367704, temp_s0->unk70);
        birdEnterLeave(D_80367704);
        func_802EDD9C(temp_s0, &D_80367704->unk10);
        if ((arg0->state != GAME_STATE_DEMO_PILOT) && (arg0->unkA2 == 0)) {
            sndSetMusic(BGM_BIRDMAN);
        }
        break;
    }
    hudInit();
    camera_802D4DE8(temp_s0->unk70, 0);
    if (arg0->unkA2 == 0) {
        hudText_8031D8E0(EU_TEXT_START, 1.5f, 8.0f);
    }
    arg0->unkA1 = 0;
    func_8032B508(temp_s0->unk74);
    func_80313E0C(0.0f);
    fdrSetBlen(sp28);
    fdr_802E68B0(1);
    if (arg0->unkA2 == 0) {
        sndSetMusicState(MUS_STATE_PLAY_SEQ);
        func_8033FCD0(temp_s0->veh);
    }
    uvEventPost(0xB, 0);
    return GAME_STATE_TEST_UPDATE;
}

// ---------------------------------------------------------------------------
//  7. func_802ECE94 (Teardown both players cleanly when gSplitActive == 1)
// ---------------------------------------------------------------------------
RECOMP_PATCH void func_802ECE94(Unk80362690* arg0) {
    Unk80362690_Unk0* temp_s0;

    if (gSplitActive) {
        sSplitPlayerValid[0] = 0;
        sSplitPlayerValid[1] = 0;
        sSplitCollCooldown = 0.0f;
        pw64_player_switch(1);
        temp_s0 = &arg0->unkC[0];
        if (temp_s0->vehicleData != NULL) {
            switch (temp_s0->veh) {
            case VEHICLE_HANG_GLIDER:
                hangGliderEnterLeave(temp_s0->vehicleData);
                func_802EF328(temp_s0->vehicleData);
                break;
            case VEHICLE_GYROCOPTER:
                gyrocopterEnterLeave(temp_s0->vehicleData);
                func_802F5F80(temp_s0->vehicleData);
                break;
            case VEHICLE_ROCKET_BELT:
                rocketBeltEnterLeave(temp_s0->vehicleData);
                func_80325100(temp_s0->vehicleData);
                break;
            case VEHICLE_CANNONBALL:
                cannonLevelEnterLeave(temp_s0->vehicleData);
                cannonEndTarget(temp_s0->vehicleData);
                break;
            case VEHICLE_SKY_DIVING:
                skydivingEnterLeave(temp_s0->vehicleData);
                func_8032FE4C(temp_s0->vehicleData);
                break;
            case VEHICLE_JUMBLE_HOPPER:
                jumbleHopperEnterLeave(temp_s0->vehicleData);
                func_802FA290(temp_s0->vehicleData);
                break;
            case VEHICLE_BIRDMAN:
                birdEnterLeave(temp_s0->vehicleData);
                bird_802CC51C(temp_s0->vehicleData);
                break;
            }
            hud_8031DAA8(0, 0.0f);
            hudGetState()->renderFlags = 0;
            temp_s0->unk7C = 0;
            temp_s0->unk80 = 0.0f;
        }
        uvChan_80204A8C(1, 0); // disable channel 1 outside split-screen
        uvChan_80204A8C(0, 3);

        pw64_player_switch(0);
        restoreFullViewport(arg0->unkC[0].unk70);
        gSplitActive = 0;
        pw64_split_pads(0);
        gOnlineActive = 0;
        gSplitRenderPlayer = -1;
    }

    temp_s0 = &arg0->unkC[arg0->unk9C];
    uvEventPost(0xD, 0);
    if (arg0->unkA2 == 0) {
        func_8033FCD0(0xFF);
    }
    if (temp_s0->vehicleData != NULL) {
        if (!arg0->unkA4 && (arg0->unkA2 == 0) && !gFreePlayActive) {
            saveFileWrite(temp_s0->unk8A);
        }
        switch (temp_s0->veh) {
        case VEHICLE_HANG_GLIDER:
            hangGliderEnterLeave(temp_s0->vehicleData);
            func_802EF328(temp_s0->vehicleData);
            break;
        case VEHICLE_GYROCOPTER:
            gyrocopterEnterLeave(temp_s0->vehicleData);
            func_802F5F80(temp_s0->vehicleData);
            break;
        case VEHICLE_ROCKET_BELT:
            rocketBeltEnterLeave(temp_s0->vehicleData);
            func_80325100(temp_s0->vehicleData);
            break;
        case VEHICLE_CANNONBALL:
            cannonLevelEnterLeave(temp_s0->vehicleData);
            cannonEndTarget(temp_s0->vehicleData);
            break;
        case VEHICLE_SKY_DIVING:
            skydivingEnterLeave(temp_s0->vehicleData);
            func_8032FE4C(temp_s0->vehicleData);
            break;
        case VEHICLE_JUMBLE_HOPPER:
            jumbleHopperEnterLeave(temp_s0->vehicleData);
            func_802FA290(temp_s0->vehicleData);
            break;
        case VEHICLE_BIRDMAN:
            birdEnterLeave(temp_s0->vehicleData);
            bird_802CC51C(temp_s0->vehicleData);
            break;
        }
        taskDeinitLevel();
        windObjDeinit();
        level_8030BA60();
        if (arg0->unkA2 == 0) {
            sndSetMusicState(MUS_STATE_STOP_SEQ);
        }
        hud_8031DAA8(0, 0.0f);
        hudGetState()->renderFlags = 0;
        temp_s0->unk7C = 0;
        temp_s0->unk80 = 0.0f;
    }
}

// ---------------------------------------------------------------------------
//  7b. 2P Player-to-Player Collision (Off / Bounce / Crash) & Radar Marker
// ---------------------------------------------------------------------------
static s32 splitReadPlayerPhys(Unk80362690_Unk0* slot, Vec3F* pos, Vec3F* vel, f32* radius, f32* minKick, s32* collidable, s32* realm) {
    if (slot == NULL || slot->vehicleData == NULL) {
        return 0;
    }
    *realm = 0;
    *collidable = 0;
    switch (slot->veh) {
    case VEHICLE_HANG_GLIDER: {
        HangGliderData* hg = (HangGliderData*)slot->vehicleData;
        pos->x = hg->unk10.m[3][0];
        pos->y = hg->unk10.m[3][1];
        pos->z = hg->unk10.m[3][2];
        *vel = hg->unk1A4;
        *radius = 3.2f;
        *minKick = 9.0f;
        *collidable = (hg->unk8C == 0 || hg->unk8C == 1);
        return 1;
    }
    case VEHICLE_ROCKET_BELT: {
        RocketBeltData* rb = (RocketBeltData*)slot->vehicleData;
        pos->x = rb->unk10.m[3][0];
        pos->y = rb->unk10.m[3][1];
        pos->z = rb->unk10.m[3][2];
        *vel = rb->unk1E8;
        *radius = 1.6f;
        *minKick = 8.0f;
        *collidable = (rb->unk90 == 0 || rb->unk90 == 1);
        return 1;
    }
    case VEHICLE_GYROCOPTER: {
        GyrocopterData* gc = (GyrocopterData*)slot->vehicleData;
        pos->x = gc->unk10.m[3][0];
        pos->y = gc->unk10.m[3][1];
        pos->z = gc->unk10.m[3][2];
        *vel = gc->unk19C;
        *radius = 3.2f;
        *minKick = 10.0f;
        *collidable = (gc->unkC0 == 0 || gc->unkC0 == 1);
        return 1;
    }
    case VEHICLE_CANNONBALL: {
        CannonballData* cb = (CannonballData*)slot->vehicleData;
        pos->x = cb->unk14.m[3][0];
        pos->y = cb->unk14.m[3][1];
        pos->z = cb->unk14.m[3][2];
        *vel = cb->unk1C4;
        *radius = 1.5f;
        *minKick = 12.0f;
        *collidable = (cb->unkD4 == 1) && ((D_8034F850 - cb->unkC8) >= 0.45f);
        return 1;
    }
    case VEHICLE_SKY_DIVING: {
        SkyDivingData* sd = (SkyDivingData*)slot->vehicleData;
        pos->x = sd->unk10.m[3][0];
        pos->y = sd->unk10.m[3][1];
        pos->z = sd->unk10.m[3][2];
        *vel = sd->unk160;
        *radius = 1.6f;
        *minKick = 5.0f;
        *realm = (sd->unk264 == 1.0f) ? 1 : 0;
        *collidable = (sd->unk70 == 0 || sd->unk70 == 1);
        return 1;
    }
    case VEHICLE_JUMBLE_HOPPER: {
        JumbleHopperData* jh = (JumbleHopperData*)slot->vehicleData;
        pos->x = jh->unk74.m[3][0];
        pos->y = jh->unk74.m[3][1];
        pos->z = jh->unk74.m[3][2];
        *vel = jh->unk15C;
        *radius = 1.6f;
        *minKick = 8.0f;
        *collidable = (jh->unk4C <= 3);
        return 1;
    }
    case VEHICLE_BIRDMAN: {
        BirdmanData* bm = (BirdmanData*)slot->vehicleData;
        pos->x = bm->unk10.m[3][0];
        pos->y = bm->unk10.m[3][1];
        pos->z = bm->unk10.m[3][2];
        *vel = bm->unk218;
        *radius = 2.0f;
        *minKick = 8.0f;
        *collidable = (bm->unk104 == 0 || bm->unk104 == 1);
        return 1;
    }
    default:
        return 0;
    }
}

static void splitApplyPlayerCollision(Unk80362690_Unk0* slot, const Vec3F* newPos, const Vec3F* newVel, s32 triggerCrash, f32 spinSign) {
    if (slot == NULL || slot->vehicleData == NULL) {
        return;
    }
    switch (slot->veh) {
    case VEHICLE_HANG_GLIDER: {
        HangGliderData* hg = (HangGliderData*)slot->vehicleData;
        hg->unk10.m[3][0] = newPos->x;
        hg->unk10.m[3][1] = newPos->y;
        hg->unk10.m[3][2] = newPos->z;
        hg->unk308 = *newPos;
        hg->unk1A4 = *newVel;
        uvMat4LocalToWorld(&hg->unk10C, &hg->unk18C, &hg->unk1A4);
        hg->unk1B0 = uvVec3Len(&hg->unk1A4);
        if (triggerCrash) {
            hg->unk8C = 2;
            hg->unkEC = 0.0f;
            hg->unk1D4 = spinSign * 4.5f;
            hg->unk1D0 = 2.5f;
        } else {
            hg->unk1D4 += spinSign * 1.6f;
        }
        uvDobjPosm(hg->objId, 0, &hg->unk10);
        break;
    }
    case VEHICLE_ROCKET_BELT: {
        RocketBeltData* rb = (RocketBeltData*)slot->vehicleData;
        rb->unk10.m[3][0] = newPos->x;
        rb->unk10.m[3][1] = newPos->y;
        rb->unk10.m[3][2] = newPos->z;
        rb->unk374 = *newPos;
        rb->unk1E8 = *newVel;
        uvMat4LocalToWorld(&rb->unk11C, &rb->unk1DC, &rb->unk1E8);
        rb->unk1F4 = uvVec3Len(&rb->unk1E8);
        if (triggerCrash) {
            rb->unk90 = 2;
            rb->unkF4 = 0.0f;
        } else {
            rb->unk214.y += spinSign * 2.0f;
        }
        uvDobjPosm(rb->objId, 0, &rb->unk10);
        break;
    }
    case VEHICLE_GYROCOPTER: {
        GyrocopterData* gc = (GyrocopterData*)slot->vehicleData;
        gc->unk10.m[3][0] = newPos->x;
        gc->unk10.m[3][1] = newPos->y;
        gc->unk10.m[3][2] = newPos->z;
        gc->unk668 = *newPos;
        gc->unk19C = *newVel;
        uvMat4LocalToWorld(&gc->unk110, &gc->unk190, &gc->unk19C);
        if (triggerCrash) {
            gc->unkC0 = 2;
            gc->unk1C8.x = 3.0f;
            gc->unk1C8.y = spinSign * 4.5f;
            gc->unk1C8.z = spinSign * 2.5f;
        } else {
            gc->unk1C8.y += spinSign * 1.4f;
        }
        uvDobjPosm(gc->objId, 0, &gc->unk10);
        break;
    }
    case VEHICLE_CANNONBALL: {
        CannonballData* cb = (CannonballData*)slot->vehicleData;
        cb->unk14.m[3][0] = newPos->x;
        cb->unk14.m[3][1] = newPos->y;
        cb->unk14.m[3][2] = newPos->z;
        cb->unk294 = *newPos;
        cb->unk1C4 = *newVel;
        if (triggerCrash) {
            cb->unk1C4.z -= 16.0f;
        }
        uvMat4LocalToWorld(&cb->unk138, &cb->unk1B8, &cb->unk1C4);
        cb->unk1D0 = uvVec3Len(&cb->unk1C4);
        uvDobjPosm(cb->objId, 0, &cb->unk14);
        break;
    }
    case VEHICLE_SKY_DIVING: {
        SkyDivingData* sd = (SkyDivingData*)slot->vehicleData;
        sd->unk10.m[3][0] = newPos->x;
        sd->unk10.m[3][1] = newPos->y;
        sd->unk10.m[3][2] = newPos->z;
        sd->unk230 = *newPos;
        sd->unk160 = *newVel;
        if (triggerCrash) {
            sd->unk70 = 3;
        }
        uvDobjPosm(sd->objId, 0, &sd->unk10);
        break;
    }
    case VEHICLE_JUMBLE_HOPPER: {
        JumbleHopperData* jh = (JumbleHopperData*)slot->vehicleData;
        jh->unk74.m[3][0] = newPos->x;
        jh->unk74.m[3][1] = newPos->y;
        jh->unk74.m[3][2] = newPos->z;
        jh->unkF4 = *newPos;
        jh->unk670 = *newPos;
        jh->unk15C = *newVel;
        if (!triggerCrash && jh->unk15C.z < 4.0f) {
            jh->unk15C.z += 4.5f;
        }
        jh->unk180 = uvVec3Len(&jh->unk15C);
        if (triggerCrash) {
            jh->unk4C = 5;
        }
        uvDobjPosm(jh->objId, 0, &jh->unk74);
        break;
    }
    case VEHICLE_BIRDMAN: {
        BirdmanData* bm = (BirdmanData*)slot->vehicleData;
        bm->unk10.m[3][0] = newPos->x;
        bm->unk10.m[3][1] = newPos->y;
        bm->unk10.m[3][2] = newPos->z;
        bm->unk400 = *newPos;
        bm->unk218 = *newVel;
        uvMat4LocalToWorld(&bm->unk180, &bm->unk200, &bm->unk218);
        bm->unk224 = uvVec3Len(&bm->unk218);
        if (triggerCrash) {
            bm->unk104 = 2;
        } else {
            bm->unk248 += spinSign * 1.8f;
        }
        uvDobjPosm(bm->objId, 0, &bm->unk10);
        break;
    }
    default:
        break;
    }
}

static s32 splitGetVehiclePose(Unk80362690_Unk0* slot, Mtx4F* outPose) {
    if (slot->vehicleData == NULL) {
        return 0;
    }
    switch (slot->veh) {
    case VEHICLE_HANG_GLIDER:
        uvMat4Copy(outPose, &((HangGliderData*)slot->vehicleData)->unk10);
        return 1;
    case VEHICLE_ROCKET_BELT:
        uvMat4Copy(outPose, &((RocketBeltData*)slot->vehicleData)->unk10);
        return 1;
    case VEHICLE_GYROCOPTER:
        uvMat4Copy(outPose, &((GyrocopterData*)slot->vehicleData)->unk10);
        return 1;
    case VEHICLE_CANNONBALL:
        uvMat4Copy(outPose, &((CannonballData*)slot->vehicleData)->unk14);
        return 1;
    case VEHICLE_SKY_DIVING:
        uvMat4Copy(outPose, &((SkyDivingData*)slot->vehicleData)->unk10);
        return 1;
    case VEHICLE_JUMBLE_HOPPER:
        uvMat4Copy(outPose, &((JumbleHopperData*)slot->vehicleData)->unk74);
        return 1;
    case VEHICLE_BIRDMAN:
        uvMat4Copy(outPose, &((BirdmanData*)slot->vehicleData)->unk10);
        return 1;
    default:
        return 0;
    }
}

// Pose and velocity of the vehicle in a state packet.
static void splitOnlineFillPose(Unk80362690_Unk0* slot, OnlineStatePacket* pkt) {
    Mtx4F pose;
    Vec3F pos, vel;
    f32 rad, mk;
    s32 coll, realm;
    s32 r, c;

    if (splitGetVehiclePose(slot, &pose)) {
        pkt->flags |= 8u;
        for (r = 0; r < 4; r++) {
            for (c = 0; c < 4; c++) {
                pkt->pose[r * 4 + c] = pose.m[r][c];
            }
        }
    }
    if (splitReadPlayerPhys(slot, &pos, &vel, &rad, &mk, &coll, &realm)) {
        pkt->vel[0] = vel.x;
        pkt->vel[1] = vel.y;
        pkt->vel[2] = vel.z;
    }
}

static void splitOnlineSendLocalState(Unk80362690* arg0, s32 localP) {
    OnlineStatePacket pkt;
    Unk80362690_Unk0* slot;

    uvMemSet(&pkt, 0, sizeof(pkt));
    pw64_player_switch(localP);
    slot = &arg0->unkC[0];

    pkt.seq = ++sOnlineStateSeq;
    pkt.simTime = D_8034F850;
    pkt.veh = slot->veh;
    pkt.flags = 0;
    splitOnlineFillPose(slot, &pkt);
    if (sPlayerDone[localP]) {
        pkt.flags |= 1u;
    }
    if (sSplitStats[localP].status == SPLIT_STATUS_CRASHED) {
        pkt.flags |= 2u;
    }
    if (sSplitStats[localP].status == SPLIT_STATUS_WATER) {
        pkt.flags |= 4u;
    }
    pkt.status       = sSplitStats[localP].status;
    pkt.ringsCleared = sSplitStats[localP].ringsCleared;
    pkt.ballsPopped  = sSplitStats[localP].ballsPopped;
    pkt.targetsHit   = sSplitStats[localP].targetsHit;
    pkt.ringPts      = sSplitStats[localP].ringPts;
    pkt.ballPts      = sSplitStats[localP].ballPts;
    pkt.targetPts    = sSplitStats[localP].targetPts;
    pkt.hoverPts     = sSplitStats[localP].hoverPts;
    pkt.skyPts       = sSplitStats[localP].skyPts;
    pkt.impactPts    = sSplitStats[localP].impactPts;
    pkt.accuracyPts  = sSplitStats[localP].accuracyPts;
    pkt.timePts      = sSplitStats[localP].timePts;
    pkt.altPts       = sSplitStats[localP].altPts;
    pkt.penaltyPts   = sSplitStats[localP].penaltyPts;
    pkt.cannonPts[0] = sSplitStats[localP].cannonPts[0];
    pkt.cannonPts[1] = sSplitStats[localP].cannonPts[1];
    pkt.cannonPts[2] = sSplitStats[localP].cannonPts[2];
    pkt.cannonPts[3] = sSplitStats[localP].cannonPts[3];
    pkt.cannonTotal  = sSplitStats[localP].cannonTotal;
    pkt.totalScore   = sSplitStats[localP].totalScore;
    pkt.flightTime   = sSplitStats[localP].flightTime;

    pw64_online_send_state(&pkt);
}

// Moves the other machine's vehicle to where its state packet says.
static void splitOnlineApplyRemotePose(Unk80362690* arg0, s32 remoteP, const OnlineStatePacket* rem) {
    Unk80362690_Unk0* slot;
    Mtx4F pose;
    Vec3F newPos;
    s32 r, c;

    if ((rem->flags & 8u) == 0u) {
        return;
    }

    for (r = 0; r < 4; r++) {
        for (c = 0; c < 4; c++) {
            pose.m[r][c] = rem->pose[r * 4 + c];
        }
    }
    if (pose.m[3][3] < 0.5f || pose.m[3][3] > 1.5f) {
        return;
    }
    newPos.x = pose.m[3][0];
    newPos.y = pose.m[3][1];
    newPos.z = pose.m[3][2];

    pw64_player_switch(remoteP);
    slot = &arg0->unkC[0];
    func_802EDDEC(&pose);
    uvMat4Copy(&slot->unk2C, &pose);
    sSplitPlayerPos[remoteP] = newPos;
    sSplitPlayerValid[remoteP] = 1;
    func_8033F6F8(&slot->unk2C, &slot->unk2C);
}

static void splitOnlineApplyRemoteState(Unk80362690* arg0, s32 remoteP) {
    OnlineStatePacket rem;

    if (!pw64_online_recv_state(&rem)) {
        return;
    }

    // Update remote stats continuously (keeps scores & status live)
    sSplitStats[remoteP].status       = (u8)rem.status;
    sSplitStats[remoteP].ringsCleared = (u8)rem.ringsCleared;
    sSplitStats[remoteP].ballsPopped  = (u8)rem.ballsPopped;
    sSplitStats[remoteP].targetsHit   = (u8)rem.targetsHit;
    sSplitStats[remoteP].ringPts      = (s16)rem.ringPts;
    sSplitStats[remoteP].ballPts      = (s16)rem.ballPts;
    sSplitStats[remoteP].targetPts    = (s16)rem.targetPts;
    sSplitStats[remoteP].hoverPts     = (s16)rem.hoverPts;
    sSplitStats[remoteP].skyPts       = (s16)rem.skyPts;
    sSplitStats[remoteP].impactPts    = (s16)rem.impactPts;
    sSplitStats[remoteP].accuracyPts  = (s16)rem.accuracyPts;
    sSplitStats[remoteP].timePts      = (s16)rem.timePts;
    sSplitStats[remoteP].altPts       = (s16)rem.altPts;
    sSplitStats[remoteP].penaltyPts   = (s16)rem.penaltyPts;
    sSplitStats[remoteP].cannonPts[0] = (s16)rem.cannonPts[0];
    sSplitStats[remoteP].cannonPts[1] = (s16)rem.cannonPts[1];
    sSplitStats[remoteP].cannonPts[2] = (s16)rem.cannonPts[2];
    sSplitStats[remoteP].cannonPts[3] = (s16)rem.cannonPts[3];
    sSplitStats[remoteP].cannonTotal  = (s16)rem.cannonTotal;
    sSplitStats[remoteP].totalScore   = (s16)rem.totalScore;
    sSplitStats[remoteP].flightTime   = rem.flightTime;
    if (rem.flags & 1u) {
        sPlayerDone[remoteP] = 1;
        sSplitStats[remoteP].finished = 1;
    }

    splitOnlineApplyRemotePose(arg0, remoteP, &rem);
}

static void splitUpdatePlayersAndCollision(Unk80362690* arg0) {
    Vec3F pos[2];
    Vec3F vel[2];
    f32 radius[2] = { 0.0f, 0.0f };
    f32 minKick[2] = { 8.0f, 8.0f };
    s32 coll[2] = { 0, 0 };
    s32 realm[2] = { 0, 0 };
    s32 p;
    s32 mode;

    for (p = 0; p < 2; p++) {
        pw64_player_switch(p);
        sSplitPlayerValid[p] = splitReadPlayerPhys(&arg0->unkC[0], &pos[p], &vel[p], &radius[p], &minKick[p], &coll[p], &realm[p]);
        if (sSplitPlayerValid[p]) {
            sSplitPlayerPos[p] = pos[p];
        }
        if (gFreePlayActive && !freeplayFlying(p)) {
            coll[p] = 0;
        }
    }

    if (sSplitCollCooldown > 0.0f) {
        sSplitCollCooldown -= D_8034F854;
        if (sSplitCollCooldown < 0.0f) {
            sSplitCollCooldown = 0.0f;
        }
    }

    mode = gOnlineActive ? sOnlineCollMode : (gFreePlayActive ? freeplayCollisionMode() : pw64_split_collision_mode());
    if (mode == SPLIT_COLLISION_OFF) {
        pw64_player_switch(gOnlineActive ? sOnlineLocalPlayer : 0);
        return;
    }

    // 2.0s start grace period + both players active in same realm
    if ((D_8034F850 < 2.0f) || (sSplitCollCooldown > 0.0f) ||
        !sSplitPlayerValid[0] || !sSplitPlayerValid[1] ||
        !coll[0] || !coll[1] || (realm[0] != realm[1])) {
        pw64_player_switch(gOnlineActive ? sOnlineLocalPlayer : 0);
        return;
    }

    {
        f32 dx = pos[1].x - pos[0].x;
        f32 dy = pos[1].y - pos[0].y;
        f32 dz = pos[1].z - pos[0].z;
        f32 distSq = (dx * dx) + (dy * dy) + (dz * dz);
        f32 minDist = radius[0] + radius[1];

        if (distSq < (minDist * minDist)) {
            f32 dist = uvSqrtF(distSq);
            Vec3F n;
            f32 overlap;
            f32 vn;
            f32 kick;
            f32 restitution = (arg0->unkC[0].veh == VEHICLE_SKY_DIVING) ? 0.45f : 0.75f;
            s32 triggerCrash = (mode == SPLIT_COLLISION_CRASH);

            if (dist > 0.001f) {
                n.x = dx / dist;
                n.y = dy / dist;
                n.z = dz / dist;
            } else {
                n.x = 1.0f;
                n.y = 0.0f;
                n.z = 0.0f;
            }

            overlap = (minDist - dist) * 0.52f;
            pos[0].x -= n.x * overlap;
            pos[0].y -= n.y * overlap;
            pos[0].z -= n.z * overlap;
            pos[1].x += n.x * overlap;
            pos[1].y += n.y * overlap;
            pos[1].z += n.z * overlap;

            vn = ((vel[1].x - vel[0].x) * n.x) +
                 ((vel[1].y - vel[0].y) * n.y) +
                 ((vel[1].z - vel[0].z) * n.z);

            kick = (vn < 0.0f) ? (-(1.0f + restitution) * vn * 0.5f) : 0.0f;
            if (kick < minKick[0]) {
                kick = minKick[0];
            }
            if (triggerCrash && kick < 14.0f) {
                kick = 14.0f;
            }
            if (kick > 35.0f) {
                kick = 35.0f;
            }

            vel[0].x -= n.x * kick;
            vel[0].y -= n.y * kick;
            vel[0].z -= n.z * kick;
            vel[1].x += n.x * kick;
            vel[1].y += n.y * kick;
            vel[1].z += n.z * kick;

            if (gOnlineActive) {
                pw64_player_switch(sOnlineLocalPlayer);
                splitApplyPlayerCollision(&arg0->unkC[0], &pos[sOnlineLocalPlayer], &vel[sOnlineLocalPlayer], triggerCrash,
                                          (sOnlineLocalPlayer == 0) ? -1.0f : 1.0f);
                sSplitPlayerPos[sOnlineLocalPlayer] = pos[sOnlineLocalPlayer];
                pw64_online_send_event(ONLINE_EVENT_COLLISION, (u32)mode, (u32)(s32)kick);
            } else {
                for (p = 0; p < 2; p++) {
                    pw64_player_switch(p);
                    splitApplyPlayerCollision(&arg0->unkC[0], &pos[p], &vel[p], triggerCrash, (p == 0) ? -1.0f : 1.0f);
                    sSplitPlayerPos[p] = pos[p];
                }
            }

            sSplitCollCooldown = triggerCrash ? 1.0f : 0.35f;
            sndPlaySfx(triggerCrash ? SFX_CRASH_LANDING_REVEAL : SFX_GYRO_MISSILE_HIT);
            pw64_debug(0xC011, mode, (s32)(dist * 100.0f), (s32)kick);
        }
    }

    pw64_player_switch(gOnlineActive ? sOnlineLocalPlayer : 0);
}

void splitDrawRadarOtherPlayer(s32 x, s32 y, f32 xOff, f32 yOff, f32 pitch) {
    Mtx4F centerMtx;
    Mtx4F rotMtx;
    f32 dx;
    f32 dy;
    f32 dist;
    f32 bearing;
    f32 zAng;
    s32 other;
    u8 r, g, b;

    if (gOnlineActive) {
        other = 1 - sOnlineLocalPlayer;
    } else if (gSplitActive && gSplitRenderPlayer >= 0) {
        other = 1 - gSplitRenderPlayer;
    } else {
        return;
    }
    if (!sSplitPlayerValid[other]) {
        return;
    }

    // High-contrast distinct colors on the blue radar:
    // P1 sees P2 as bright Cyan; P2 sees P1 as bright Magenta.
    if (other == 1) {
        r = 0x00; g = 0xFF; b = 0xFF;
    } else {
        r = 0xFF; g = 0x38; b = 0xFF;
    }

    dx = sSplitPlayerPos[other].x - xOff;
    dy = sSplitPlayerPos[other].y - yOff;
    if ((dx == 0.0f) && (dy == 0.0f)) {
        dist = 0.001f;
        bearing = 0.0f;
    } else {
        func_80313430(dx, dy, 0.0f, &dist, &bearing, &zAng);
    }
    bearing -= pitch;
    bearing -= 1.5707963f;
    if (bearing > 3.1415927f) {
        bearing -= 6.2831855f;
    }
    if (bearing <= -3.1415927f) {
        bearing += 6.2831855f;
    }

    uvMat4SetIdentity(&centerMtx);
    uvMat4LocalTranslate(&centerMtx, (f32)(x + 35), (f32)(y - 35), 0.0f);
    uvGfxMtxViewLoad(&centerMtx, 1);

    uvGfxStatePush();
    uvGfxClearFlags(GFX_STATE_XLU | GFX_STATE_AA | GFX_STATE_ZBUFFER);
    uvGfxBindTexture(GFX_STATE_TEXTURE_NONE);

    if (dist > 746.0f) {
        // Out of radar range: directional arrow on the outer rim
        uvMat4SetIdentity(&rotMtx);
        uvMat4RotateAxis(&rotMtx, bearing, 'z');
        uvMat4LocalTranslate(&rotMtx, 0.0f, 29.0f, 0.0f);
        uvGfxMtxViewMul(&rotMtx, 1);

        uvVtxBeginPoly();
        uvVtx( 0,  3, 0, 0, 0, 0x00, 0x00, 0x00, 0xFF);
        uvVtx(-5, -5, 0, 0, 0, 0x00, 0x00, 0x00, 0xFF);
        uvVtx( 5, -5, 0, 0, 0, 0x00, 0x00, 0x00, 0xFF);
        uvVtxEndPoly();

        uvVtxBeginPoly();
        uvVtx( 0,  2, 0, 0, 0, r, g, b, 0xFF);
        uvVtx(-3, -4, 0, 0, 0, r, g, b, 0xFF);
        uvVtx( 3, -4, 0, 0, 0, r, g, b, 0xFF);
        uvVtxEndPoly();

        uvGfxMtxViewPop();
    } else {
        f32 rDist = dist * 0.0375f;
        s16 px = (s16)(s32)(uvSinF(bearing) * -rDist);
        s16 py = (s16)(s32)(uvCosF(bearing) * rDist);

        // Crisp diamond marker with black outline (CCW front-facing winding)
        uvVtxBeginPoly();
        uvVtx(px,     py - 4, 0, 0, 0, 0x00, 0x00, 0x00, 0xFF);
        uvVtx(px + 4, py,     0, 0, 0, 0x00, 0x00, 0x00, 0xFF);
        uvVtx(px,     py + 4, 0, 0, 0, 0x00, 0x00, 0x00, 0xFF);
        uvVtx(px - 4, py,     0, 0, 0, 0x00, 0x00, 0x00, 0xFF);
        uvVtxEndPoly();

        uvVtxBeginPoly();
        uvVtx(px,     py - 3, 0, 0, 0, r, g, b, 0xFF);
        uvVtx(px + 3, py,     0, 0, 0, r, g, b, 0xFF);
        uvVtx(px,     py + 3, 0, 0, 0, r, g, b, 0xFF);
        uvVtx(px - 3, py,     0, 0, 0, r, g, b, 0xFF);
        uvVtxEndPoly();
    }

    uvGfxStatePop();
    uvGfxMtxViewPop();
}

// ---------------------------------------------------------------------------
//  8. gameUpdateStateTestUpdate (2P Hang Glider loop + 1P original)
// ---------------------------------------------------------------------------
static void splitRenderDivider(void) {
    gEXSetScissorWideFrame(gGfxDisplayListHead++);
    gDPPipeSync(gGfxDisplayListHead++);
    gDPSetCycleType(gGfxDisplayListHead++, G_CYC_FILL);
    gDPSetFillColor(gGfxDisplayListHead++, GPACK_RGBA5551(0, 0, 0, 1) << 16 | GPACK_RGBA5551(0, 0, 0, 1));
    gEXFillRectangle(gGfxDisplayListHead++, G_EX_ORIGIN_LEFT, G_EX_ORIGIN_RIGHT, 0, 119, 0, 121);
    gDPPipeSync(gGfxDisplayListHead++);
    gDPSetCycleType(gGfxDisplayListHead++, G_CYC_2CYCLE);
}

static void splitRecordPlayerFinish(s32 p, Unk80362690_Unk0* sp6C) {
    if (sSplitStats[p].finished) {
        return;
    }
    sSplitStats[p].finished = 1;
    sSplitStats[p].flightTime = D_8034F850;
    if (sp6C->unk7A != 0 || sp6C->unkA == 4) {
        sSplitStats[p].status = SPLIT_STATUS_CRASHED;
    } else if (sp6C->unkA == 3) {
        sSplitStats[p].status = SPLIT_STATUS_WATER;
    } else if (sp6C->unk74 != NULL && sp6C->unk74->unk3C != 0) {
        sSplitStats[p].status = SPLIT_STATUS_CRASHED;
    } else if (sp6C->unk74 != NULL && sp6C->unk74->landedDist < 9000.0f) {
        sSplitStats[p].status = SPLIT_STATUS_LANDED_OK;
    } else if (sp6C->unkA == 5 || sp6C->unk79 != 0) {
        sSplitStats[p].status = SPLIT_STATUS_LANDED_OK;
    } else {
        sSplitStats[p].status = SPLIT_STATUS_LANDED_OUT;
    }
}

// Renders both views into our large extended-RDRAM sub-display-list.
static void splitRenderBothViews(Unk80362690* arg0) {
    Gfx* savedHead;
    Gfx* subDL;
    s32 p;

    uvGfxBegin();
    subDL = sSplitDL[gGfxFbIndex];
    gSPDisplayList(gGfxDisplayListHead++, subDL);
    savedHead = gGfxDisplayListHead;
    gGfxDisplayListHead = subDL;

    for (p = 0; p < 2; p++) {
        pw64_player_switch(p);
        gSplitRenderPlayer = p;
        func_8034B624(arg0->unkC[0].unk70);
        // Draw the 2px center divider inside each half's framebuffer pair under a
        // full-height wide scissor so RT64 sees a 4:3 fbPair.scissorRect (adjustRatio=true)
        // for BOTH P1 and P2, keeping 2D HUD sprites/fonts unstretched in widescreen.
        splitRenderDivider();
    }
    gSplitRenderPlayer = -1;

    gSPEndDisplayList(gGfxDisplayListHead++);
    gGfxDisplayListHead = savedHead;
    uvGfxEnd();

    pw64_player_switch(0);
    func_80313D74();
}

// The other machine reports a collision between the two vehicles.
static void splitOnlineRemoteCollision(Unk80362690* arg0, s32 localP, u32 mode) {
    Vec3F posL, velL;
    f32 radL, mkL;
    s32 collL, realmL;
    s32 trigCrash = (mode == SPLIT_COLLISION_CRASH);

    if (sSplitCollCooldown > 0.0f) {
        return;
    }
    pw64_player_switch(localP);
    if (splitReadPlayerPhys(&arg0->unkC[0], &posL, &velL, &radL, &mkL, &collL, &realmL)) {
        velL.z += trigCrash ? -10.0f : 6.0f;
        splitApplyPlayerCollision(&arg0->unkC[0], &posL, &velL, trigCrash, (localP == 0) ? -1.0f : 1.0f);
        sSplitCollCooldown = trigCrash ? 1.0f : 0.35f;
        sndPlaySfx(trigCrash ? SFX_CRASH_LANDING_REVEAL : SFX_GYRO_MISSILE_HIT);
    }
}

// Online: only this machine's view, on the full screen.
static void splitRenderLocalView(Unk80362690* arg0, s32 localP) {
    Gfx* savedHead;
    Gfx* subDL;

    uvGfxBegin();
    subDL = sSplitDL[gGfxFbIndex];
    gSPDisplayList(gGfxDisplayListHead++, subDL);
    savedHead = gGfxDisplayListHead;
    gGfxDisplayListHead = subDL;

    pw64_player_switch(localP);
    gSplitRenderPlayer = -1;
    func_8034B624(arg0->unkC[0].unk70);

    gSPEndDisplayList(gGfxDisplayListHead++);
    gGfxDisplayListHead = savedHead;
    uvGfxEnd();

    pw64_player_switch(localP);
    func_80313D74();
}

// Free play online: only the pose matters, no stats.
static void splitFreeSendState(Unk80362690* arg0, s32 localP, s32 flying) {
    OnlineStatePacket pkt;
    Unk80362690_Unk0* slot;

    uvMemSet(&pkt, 0, sizeof(pkt));
    pw64_player_switch(localP);
    slot = &arg0->unkC[0];
    pkt.seq = ++sOnlineStateSeq;
    pkt.simTime = D_8034F850;
    pkt.veh = slot->veh;
    pkt.flags = (freeplayFlightId() << 8) | (flying ? 0u : 1u);
    splitOnlineFillPose(slot, &pkt);
    // The words from "status" on are free in free play: score, clock, rockets.
    freeRocketsOnlineSend(&pkt.status);
    pw64_online_send_state(&pkt);
}

static void splitFreeApplyRemote(Unk80362690* arg0, s32 remoteP) {
    OnlineStatePacket rem;
    s32 flying;

    // Nothing, or still the state of an earlier flight: the other one loads.
    if (!pw64_online_recv_state(&rem) || (rem.flags >> 8) != (freeplayFlightId() & 0xFFFFFFu) ||
        rem.veh != freeplayVehicle(remoteP)) {
        freeplaySetRemoteFlying(FALSE);
        freeRocketsOnlineLost();
        return;
    }
    flying = ((rem.flags & 1u) == 0u);
    freeRocketsOnlineReceive(&rem.status, rem.pose, ((rem.flags & 8u) != 0u) && rem.pose[15] > 0.5f && rem.pose[15] < 1.5f,
                             flying, rem.veh, remoteP == 0);
    // Back in the air, at the start or after a pause: no collision at once.
    if (flying && !freeplayFlying(remoteP) && sSplitCollCooldown < 2.0f) {
        sSplitCollCooldown = 2.0f;
    }
    freeplaySetRemoteFlying(flying);
    splitOnlineApplyRemotePose(arg0, remoteP, &rem);
}

// Returns TRUE when the other player went back to the selection.
static s32 splitFreeOnlineEvents(Unk80362690* arg0, s32 localP, s32 collide) {
    u32 ev[3];
    s32 change = FALSE;

    while (pw64_online_poll_event(ev)) {
        if (ev[0] == ONLINE_EVENT_COLLISION && collide) {
            splitOnlineRemoteCollision(arg0, localP, ev[1]);
        } else if (ev[0] == ONLINE_EVENT_FREE_SELECT && ev[1] == freeplayFlightId()) {
            change = TRUE;
        } else if (ev[0] == ONLINE_EVENT_FREE_REMATCH) {
            freeplayRematchEvent(ev[1]);
        } else if (ev[0] == ONLINE_EVENT_FREE_HIT && ev[1] == freeplayFlightId()) {
            freeRocketsOnlineHit(ev[2]);
        }
    }
    return change;
}

s32 splitFreeOnlinePauseTick(Unk80362690* arg0) {
    s32 localP = freeplayLocalPlayer();
    s32 peer = freeplayCheckPeer();

    if (splitFreeOnlineEvents(arg0, localP, FALSE) && peer == FREE_PEER_OK) {
        peer = FREE_PEER_CHANGE;
    }
    splitFreeSendState(arg0, localP, FALSE);
    pw64_player_switch(localP);
    return peer;
}

// One frame of free play over the internet: this machine flies its own vehicle,
// the other one is placed where its packets say.
static s32 splitFreeOnlineUpdate(Unk80362690* arg0) {
    s32 localP = freeplayLocalPlayer();
    s32 remoteP = 1 - localP;
    Unk80362690_Unk0* slot;
    s32 peer;

    pw64_player_switch(localP);
    demoLogInput();
    uvEventPost(0xE, 0);

    proxAnimUpdate();
    level_8030BD20();
    env_802E15F0();
    func_802F89A0((localP == 1) ? &sP2Camera : D_80362E88);
    windObjFrameUpdate();

    slot = &arg0->unkC[0];
    freeRocketsBeforeMove(slot, localP);
    if (freeplayPlayerFrame(arg0, slot, localP)) {
        freeplayPlayerRestart(arg0, localP);
        freeplayPlayerFrame(arg0, slot, localP);
        sSplitCollCooldown = 2.0f;
    }
    func_8033F6F8(&slot->unk2C, &slot->unk2C);

    peer = freeplayCheckPeer();
    if (splitFreeOnlineEvents(arg0, localP, TRUE) && peer == FREE_PEER_OK) {
        peer = FREE_PEER_CHANGE;
    }
    splitFreeApplyRemote(arg0, remoteP);
    freeRocketsOnlineFrame(arg0, localP);
    splitUpdatePlayersAndCollision(arg0);
    uvEventPost(0x16, 0);

    pw64_player_switch(localP);
    slot = &arg0->unkC[0];
    taskFrameUpdate(&slot->unk2C, slot->unk20);
    splitFreeSendState(arg0, localP, freeplayFlying(localP));
    splitRenderLocalView(arg0, localP);

    if (peer != FREE_PEER_OK) {
        return freeplayPeerGone(arg0, peer);
    }
    if (freeDuelResult() != 0) {
        return freeplayDuelOver(arg0, freeDuelResult());
    }
    if (freeplayWantsPause(arg0)) {
        return freeplayPause(arg0);
    }
    return GAME_STATE_TEST_UPDATE;
}

// One frame of free play with two players on this machine. Each of them flies,
// lands or crashes and starts again on their own.
static s32 splitFreeUpdate(Unk80362690* arg0) {
    Unk80362690_Unk0* slot;
    f32 savedDt;
    s32 p;

    if (gOnlineActive) {
        return splitFreeOnlineUpdate(arg0);
    }

    pw64_player_switch(0);
    demoLogInput();
    uvEventPost(0xE, 0);

    proxAnimUpdate();
    level_8030BD20();
    env_802E15F0();
    func_802F89A0(D_80362E88);
    windObjFrameUpdate();

    for (p = 0; p < 2; p++) {
        pw64_player_switch(p);
        slot = &arg0->unkC[0];
        freeRocketsBeforeMove(slot, p);
        if (freeplayPlayerFrame(arg0, slot, p)) {
            freeplayPlayerRestart(arg0, p);
            // The first frame from the start, so that model and camera are set.
            freeplayPlayerFrame(arg0, slot, p);
            sSplitCollCooldown = 2.0f;
        }
        func_8033F6F8(&slot->unk2C, &slot->unk2C);
    }
    freeRocketsFrame(arg0, 2);

    splitUpdatePlayersAndCollision(arg0);
    uvEventPost(0x16, 0);

    pw64_player_switch(0);
    slot = &arg0->unkC[0];
    taskFrameUpdate(&slot->unk2C, slot->unk20);

    // The second player only needs the landing pads; the world ticked above.
    pw64_player_switch(1);
    slot = &arg0->unkC[0];
    savedDt = D_8034F854;
    D_8034F854 = 0.0f;
    padsFrameUpdate(&slot->unk2C);
    D_8034F854 = savedDt;

    splitRenderBothViews(arg0);

    // The duel is decided: the result, on the full screen.
    if (freeDuelResult() != 0) {
        s32 gameState;

        restoreFullViewport(arg0->unkC[0].unk70);
        gameState = freeplayDuelOver(arg0, freeDuelResult());
        if (gameState == GAME_STATE_TEST_UPDATE) {
            applySplitViewport(arg0->unkC[0].unk70, 0);
        }
        return gameState;
    }

    // Pause menu (player 1), on the full screen.
    if (freeplayWantsPause(arg0)) {
        s32 gameState;

        restoreFullViewport(arg0->unkC[0].unk70);
        gameState = freeplayPause(arg0);
        if (gameState == GAME_STATE_TEST_UPDATE) {
            applySplitViewport(arg0->unkC[0].unk70, 0);
        }
        return gameState;
    }
    return GAME_STATE_TEST_UPDATE;
}

static s32 splitVehicleUpdate(Unk80362690* arg0) {
    Unk80362690_Unk0* sp6C;
    u8 sp6B;
    f32 sp64;
    f32 sp60;
    f32 sp5C;
    s32 gameState = GAME_STATE_TEST_UPDATE;
    s32 p;

    pw64_player_switch(0);
    demoLogInput();
    uvEventPost(0xE, 0);

    // Shared world tick (once per frame)
    proxAnimUpdate();
    level_8030BD20();
    env_802E15F0();
    func_802F89A0((gOnlineActive && sOnlineLocalPlayer == 1) ? &sP2Camera : D_80362E88);
    windObjFrameUpdate();

    // Per-player vehicle physics, status, balloon/target attribution & shadow
    // (In Online mode, simulate ONLY local player at 0ms lag; remote player comes from UDP!)
    for (p = 0; p < 2; p++) {
        if (gOnlineActive && p != sOnlineLocalPlayer) {
            continue;
        }
        pw64_player_switch(p);
        sp6C = &arg0->unkC[0];

        if (!sPlayerDone[p]) {
            u8 bCnt0 = ballsGetCount();
            s16 bPts0 = ballsGetPoints();
            u8 tCnt0 = targets_803448F4();
            s16 tPts0 = targets_80344948();
            u8 bCnt1, tCnt1;
            s16 bPts1, tPts1;

            sp6B = 1;
            switch (sp6C->veh) {
            case VEHICLE_HANG_GLIDER:
                D_803676F0 = (HangGliderData*)sp6C->vehicleData;
                hangGliderMovementFrame(D_803676F0, arg0->state);
                switch (D_803676F0->unk8C) {
                case 0: sp6B = 1; break;
                case 1: sp6B = 2; break;
                case 2: sp6B = 3; break;
                case 3: sp6B = 4; break;
                case 4: sp6B = 5; break;
                }
                func_802EDAF0(sp6C, &D_803676F0->unk10, D_803676F0->unk10.m[3][2], D_803676F0->unk1B0, sp6C->unk24, 1.0f,
                              D_803676F0->unk8, D_803676F0->unk4, D_803676F0->unk8D, D_803676F0->unkE8, sp6B);
                break;
            case VEHICLE_GYROCOPTER:
                D_803676F4 = (GyrocopterData*)sp6C->vehicleData;
                gyrocopterMovementFrame(D_803676F4, arg0->state);
                switch (D_803676F4->unkC0) {
                case 0: sp6B = 1; break;
                case 1: sp6B = 2; break;
                case 2: sp6B = 3; break;
                case 3: sp6B = 4; break;
                case 4: sp6B = (D_803676F4->unk5F == 0) ? 2 : 5; break;
                }
                func_802EDAF0(sp6C, &D_803676F4->unk10, D_803676F4->unk10.m[3][2], D_803676F4->unk1A8, D_803676F4->unk54,
                              D_803676F4->fuel, D_803676F4->elapsedTime, D_803676F4->unk4, D_803676F4->unkC1, D_803676F4->unkD0, sp6B);
                if (sp6B == 5) {
                    sp6C->unkA = 5;
                }
                break;
            case VEHICLE_ROCKET_BELT:
                D_803676F8 = (RocketBeltData*)sp6C->vehicleData;
                rocketBeltMovementFrame(D_803676F8, arg0->state);
                switch (D_803676F8->unk90) {
                case 0:
                case 1: sp6B = 1; break;
                case 2: sp6B = 3; break;
                case 3: sp6B = 4; break;
                case 4: sp6B = 5; break;
                }
                func_802EDAF0(sp6C, &D_803676F8->unk10, D_803676F8->unk10.m[3][2], D_803676F8->unk1F4, D_803676F8->unk114,
                              D_803676F8->unkF8, D_803676F8->unk8, D_803676F8->unk4, D_803676F8->unk91, D_803676F8->unkE8, sp6B);
                break;
            case VEHICLE_SKY_DIVING:
                D_80367700 = (SkyDivingData*)sp6C->vehicleData;
                skydivingMovementFrame(D_80367700, arg0->state);
                switch (D_80367700->unk70) {
                case 0:
                case 1:
                case 4:
                case 5: sp6B = 1; break;
                case 2: sp6B = 5; break;
                case 3: sp6B = 4; break;
                }
                func_802EDAF0(sp6C, &D_80367700->unk10, D_80367700->unk10.m[3][2], D_80367700->unk16C, D_80367700->unk2C4, 1.0f,
                              D_80367700->unk8, D_80367700->unk4, 0, D_80367700->unkB8, sp6B);
                break;
            case VEHICLE_JUMBLE_HOPPER:
                D_80367708 = (JumbleHopperData*)sp6C->vehicleData;
                jumbleHopperMovementFrame(D_80367708, arg0->state);
                sp6B = (D_80367708->unk4C == 0xA) ? 5 : 1;
                func_802EDAF0(sp6C, &D_80367708->unk74, D_80367708->unk74.m[3][2], D_80367708->unk180, 0.0f, 1.0f,
                              D_80367708->unk8, D_80367708->unk4, 0, D_80367708->unk4F, sp6B);
                break;
            case VEHICLE_BIRDMAN:
                D_80367704 = (BirdmanData*)sp6C->vehicleData;
                birdMovementFrame(D_80367704, arg0->state);
                switch (D_80367704->unk104) {
                case 0: sp6B = 1; break;
                case 3: sp6B = 5; break;
                case 1: sp6B = 3; break;
                case 2: sp6B = 4; break;
                }
                func_802EDAF0(sp6C, &D_80367704->unk10, D_80367704->unk10.m[3][2], D_80367704->unk224, 0.0f, 1.0f,
                              D_80367704->unk8, D_80367704->unk4, 0, D_80367704->unk15C, sp6B);
                break;
            }

            bCnt1 = ballsGetCount();
            bPts1 = ballsGetPoints();
            tCnt1 = targets_803448F4();
            tPts1 = targets_80344948();
            if (bCnt1 > bCnt0) {
                sSplitStats[p].ballsPopped += (u8)(bCnt1 - bCnt0);
            }
            if (bPts1 > bPts0) {
                sSplitStats[p].ballPts += (s16)(bPts1 - bPts0);
            }
            if (tCnt1 > tCnt0) {
                sSplitStats[p].targetsHit += (u8)(tCnt1 - tCnt0);
            }
            if (tPts1 > tPts0) {
                sSplitStats[p].targetPts += (s16)(tPts1 - tPts0);
            }

            if (sp6C->unkA == 5) {
                sPlayerDone[p] = 1;
                splitRecordPlayerFinish(p, sp6C);
            }
            switch (sp6C->unk7C) {
            case 1:
                if ((D_8034F850 - sp6C->unk80) >= 1.0f) {
                    hud_8031DAA8(1, 2.5f);
                    sp6C->unk7C = 2;
                }
                break;
            case 2:
                if ((D_8034F850 - sp6C->unk80) >= 3.5f) {
                    sp6C->unk7C = 3;
                }
                break;
            case 3:
                if ((D_8034F850 - sp6C->unk80) >= 4.0f) {
                    hud_8031DAA8(2, 0.5f);
                    sp6C->unk7C = 4;
                }
                break;
            case 4:
                if ((D_8034F850 - sp6C->unk80) >= 4.5f) {
                    sPlayerDone[p] = 1;
                    splitRecordPlayerFinish(p, sp6C);
                }
                break;
            case 5:
                sPlayerDone[p] = 1;
                splitRecordPlayerFinish(p, sp6C);
                break;
            }
        }
        func_8033F6F8(&sp6C->unk2C, &sp6C->unk2C);
    }

    if (gOnlineActive) {
        s32 localP = sOnlineLocalPlayer;
        s32 remoteP = 1 - localP;
        u32 ev[3];
        OnlineLobbyInfo locL, remL;

        // Keep lobby alive in phase=3 (in_flight) & exchange 60Hz state + remote pose
        uvMemSet(&locL, 0, sizeof(locL));
        locL.phase = 3;
        locL.launchSeq = (localP == 0) ? sOnlineLaunchSeq : sOnlineLastLaunchSeq;
        locL.pilot = sSplitPilot[localP];
        locL.veh = arg0->unkC[0].veh;
        locL.cls = arg0->unkC[0].cls;
        locL.test = arg0->unkC[0].test;
        locL.collMode = (u32)sOnlineCollMode;
        pw64_online_sync_lobby(&locL, &remL);

        splitOnlineApplyRemoteState(arg0, remoteP);
        splitUpdatePlayersAndCollision(arg0);

        // Process any incoming collision event from remote peer
        while (pw64_online_poll_event(ev)) {
            if (ev[0] == ONLINE_EVENT_COLLISION) {
                splitOnlineRemoteCollision(arg0, localP, ev[1]);
            }
        }

        uvEventPost(0x16, 0);

        // Run taskFrameUpdate for the local player
        {
            f32 dummyRng = 0.0f;
            u8 rCnt0 = ringsGetCleared();
            s16 rPts0 = ringsGetPoints(&dummyRng);
            s16 hPts0 = hoverPadGetPoints();
            s32 goal;
            u8 rCnt1;
            s16 rPts1, hPts1;

            pw64_player_switch(localP);
            goal = taskFrameUpdate(&arg0->unkC[0].unk2C, arg0->unkC[0].unk20);
            rCnt1 = ringsGetCleared();
            rPts1 = ringsGetPoints(&dummyRng);
            hPts1 = hoverPadGetPoints();

            if (rCnt1 > rCnt0) {
                sSplitStats[localP].ringsCleared += (u8)(rCnt1 - rCnt0);
            }
            if (rPts1 > rPts0) {
                sSplitStats[localP].ringPts += (s16)(rPts1 - rPts0);
            }
            if (hPts1 > hPts0) {
                sSplitStats[localP].hoverPts += (s16)(hPts1 - hPts0);
            }
            if (goal == 1) {
                sPlayerDone[localP] = 1;
                splitRecordPlayerFinish(localP, &arg0->unkC[0]);
            }
        }

        // Send updated local 60 Hz pose + vel + stats to remote peer
        splitOnlineSendLocalState(arg0, localP);

        if (sPlayerDone[0] && sPlayerDone[1]) {
            gameState = GAME_STATE_RESULTS;
        }

        splitRenderLocalView(arg0, localP);
    } else {
        splitUpdatePlayersAndCollision(arg0);
        uvEventPost(0x16, 0);

        // P1 task & ring/hoverpad check (world ticks once with live dt)
        {
            f32 dummyRng = 0.0f;
            u8 rCnt0 = ringsGetCleared();
            s16 rPts0 = ringsGetPoints(&dummyRng);
            s16 hPts0 = hoverPadGetPoints();
            s32 p1Goal = taskFrameUpdate(&arg0->unkC[0].unk2C, arg0->unkC[0].unk20);
            u8 rCnt1 = ringsGetCleared();
            s16 rPts1 = ringsGetPoints(&dummyRng);
            s16 hPts1 = hoverPadGetPoints();

            if (rCnt1 > rCnt0) {
                sSplitStats[0].ringsCleared += (u8)(rCnt1 - rCnt0);
            }
            if (rPts1 > rPts0) {
                sSplitStats[0].ringPts += (s16)(rPts1 - rPts0);
            }
            if (hPts1 > hPts0) {
                sSplitStats[0].hoverPts += (s16)(hPts1 - hPts0);
            }
            if (p1Goal == 1) {
                sPlayerDone[0] = 1;
                sPlayerDone[1] = 1;
                splitRecordPlayerFinish(0, &arg0->unkC[0]);
            }
        }

        // P2 spatial ring / pad / hoverpad / bonus / jumble-hopper check (dt = 0 so timers/rotations don't double-tick)
        if (!sPlayerDone[1]) {
            f32 savedDt = D_8034F854;
            f32 dummyRng = 0.0f;
            u8 rCnt0, rCnt1;
            s16 rPts0, rPts1, hPts0, hPts1;
            s32 p2Goal = 0;
            u8 veh2;

            pw64_player_switch(1);
            sp6C = &arg0->unkC[0];
            veh2 = sp6C->veh;
            D_8034F854 = 0.0f;

            rCnt0 = ringsGetCleared();
            rPts0 = ringsGetPoints(&dummyRng);
            hPts0 = hoverPadGetPoints();

            padsFrameUpdate(&sp6C->unk2C);
            hoverPadFrameUpdate(&sp6C->unk2C);
            if ((veh2 != VEHICLE_CANNONBALL) && (veh2 != VEHICLE_SKY_DIVING)) {
                bonusFrameUpdate(&sp6C->unk2C);
            }
            if (rings_803243D8(&sp6C->unk2C) == 1) {
                p2Goal = 1;
            }
            if ((veh2 == VEHICLE_JUMBLE_HOPPER) && (func_802FB308((JumbleHopperData*)sp6C->vehicleData) == 1)) {
                p2Goal = 1;
            }

            rCnt1 = ringsGetCleared();
            rPts1 = ringsGetPoints(&dummyRng);
            hPts1 = hoverPadGetPoints();
            D_8034F854 = savedDt;

            if (rCnt1 > rCnt0) {
                sSplitStats[1].ringsCleared += (u8)(rCnt1 - rCnt0);
            }
            if (rPts1 > rPts0) {
                sSplitStats[1].ringPts += (s16)(rPts1 - rPts0);
            }
            if (hPts1 > hPts0) {
                sSplitStats[1].hoverPts += (s16)(hPts1 - hPts0);
            }
            if (p2Goal == 1) {
                sPlayerDone[0] = 1;
                sPlayerDone[1] = 1;
                splitRecordPlayerFinish(1, sp6C);
            }
            pw64_player_switch(0);
        }

        if (sPlayerDone[0] && sPlayerDone[1]) {
            gameState = GAME_STATE_RESULTS;
        }

        splitRenderBothViews(arg0);
    }

    // Pause menu (controlled by P1 START)
    sp6C = &arg0->unkC[0];
    if ((demoButtonPress(0, START_BUTTON) != 0) && (demoButtonCheck(0, A_BUTTON) == 0)) {
        if ((sp6C->unkA != 3) && (sp6C->unkA != 4)) {
            s32 savedUseFuel[2] = { 0, 0 };
            f32 savedE8[2] = { 0.0f, 0.0f };
            f32 savedF0[2] = { 0.0f, 0.0f };
            u8 pausedVeh = sp6C->veh;

            if (pausedVeh == VEHICLE_GYROCOPTER) {
                for (p = 0; p < 2; p++) {
                    GyrocopterData* gc;
                    pw64_player_switch(p);
                    gc = (GyrocopterData*)arg0->unkC[0].vehicleData;
                    savedUseFuel[p] = gc->usingFuel;
                    savedE8[p] = gc->unkE8;
                    savedF0[p] = gc->unkF0;
                    gc->usingFuel = FALSE;
                    gc->unkE8 = 0.0f;
                    gc->unkF0 = 0.0f;
                    func_802F50CC(gc);
                }
                pw64_player_switch(0);
                sp6C = &arg0->unkC[0];
            }

            gSplitRenderPlayer = -1;
            restoreFullViewport(sp6C->unk70);
            uvEventPost(0x12, 0);
            sp5C = D_8034F850;
            sndSetMusicState(MUS_STATE_PAUSE_MENU);

            switch (func_8032CF28(arg0)) {
            case 0:
                applySplitViewport(sp6C->unk70, 0);
                break;
            case 1:
                uvEventPost(0x17, 0);
                func_8032CC44(arg0);
                uvEventPost(0x18, 0);
                applySplitViewport(sp6C->unk70, 0);
                break;
            case 3:
                func_8032D51C(0);
                func_802ECE94(arg0);
                if (sp6C->unk7B == 0) {
                    D_8037DC84 = 1;
                }
                gameState = (sp6C->unk7B != 0) ? GAME_STATE_VEHICLE_CLASS_SELECT : GAME_STATE_TEST_DETAILS;
                sp6C->unk7B = 0;
                break;
            case 2:
                // Retry: clean full restart of both players
                func_8032D51C(0);
                func_802ECE94(arg0);
                gameState = GAME_STATE_TEST_SETUP;
                break;
            }
            sndSetMusicState(MUS_STATE_PAUSE_EXIT);
            D_8034F850 = sp5C;
            uvEventPost(0x13, 0);

            if (pausedVeh == VEHICLE_GYROCOPTER && gSplitActive) {
                for (p = 0; p < 2; p++) {
                    GyrocopterData* gc;
                    pw64_player_switch(p);
                    gc = (GyrocopterData*)arg0->unkC[0].vehicleData;
                    gc->usingFuel = savedUseFuel[p];
                    gc->unkE8 = savedE8[p];
                    gc->unkF0 = savedF0[p];
                    func_802F50CC(gc);
                }
                pw64_player_switch(0);
                sp6C = &arg0->unkC[0];
            }
        }
    }

    taskGet_80345CC0(&sp64, &sp60);
    if ((sp64 > 0.0f) && (sp64 < D_8034F850) && (arg0->unkA0 != 0)) {
        if ((sp6C->unkA != 3) && (sp6C->unkA != 4)) {
            hudText_8031D8E0(EU_TEXT_LAND_NOW, 1.5f, 8.0f);
            sndPlaySfx(SFX_UI_HUD_CHIME);
            taskDeinit();
            arg0->unkA0 = 0;
        }
    }
    if ((sp60 > 0.0f) && (sp60 < D_8034F850)) {
        gameState = GAME_STATE_RESULTS;
        arg0->unkA1 = 1;
        for (p = 0; p < 2; p++) {
            if (!sSplitStats[p].finished) {
                sSplitStats[p].finished = 1;
                sSplitStats[p].flightTime = D_8034F850;
                sSplitStats[p].status = SPLIT_STATUS_TIMEOUT;
            }
        }
    }

    if (gameState == GAME_STATE_RESULTS) {
        if (gOnlineActive) {
            pw64_player_switch(sOnlineLocalPlayer);
            if (!sSplitStats[sOnlineLocalPlayer].finished) {
                splitRecordPlayerFinish(sOnlineLocalPlayer, &arg0->unkC[0]);
            }
            splitOnlineSendLocalState(arg0, sOnlineLocalPlayer);
        } else {
            for (p = 0; p < 2; p++) {
                if (!sSplitStats[p].finished) {
                    pw64_player_switch(p);
                    splitRecordPlayerFinish(p, &arg0->unkC[0]);
                }
            }
        }
        pw64_player_switch(0);
        sSplitResultsPending = 1;
        uvChan_80204A8C(1, 0);
        uvChan_80204A8C(0, 3);
        restoreFullViewport(arg0->unkC[0].unk70);
    }
    return gameState;
}

RECOMP_PATCH s32 gameUpdateStateTestUpdate(Unk80362690* arg0) {
    Unk80362690_Unk0* sp6C;
    u8 sp6B;
    f32 sp64;
    f32 sp60;
    f32 sp5C;
    s32 gameState;
    s32 sp50;
    s32 sp4C;
    f32 sp48;
    f32 sp44;
    GyrocopterData* sp40;

    if (gSplitActive) {
        if (gFreePlayActive) {
            return splitFreeUpdate(arg0);
        }
        if (arg0->unkC[0].veh == VEHICLE_CANNONBALL) {
            return cannonFrame802D7B7C(arg0);
        }
        return splitVehicleUpdate(arg0);
    }
    if (gFreePlayActive) {
        return freeplayUpdate(arg0);
    }

    // ---- Original single-player path ----
    sp6C = &arg0->unkC[arg0->unk9C];
    gameState = GAME_STATE_TEST_UPDATE;
    if ((D_8036770C == 0) && arg0->unkA4 && (D_8036770C == 0)) {
        demoSetRecMode(2);
        D_8036770C = 1;
    }
    demoLogInput();
    uvEventPost(0xE, 0);
    if (arg0->unkA4 && ((demoGetRecMode() == 0) || ((sp50 = uvControllerButtonPress(arg0->unk9C, A_BUTTON | B_BUTTON | START_BUTTON)) != 0))) {
        sndPlaySfx(SFX_UI_CANCEL);
        func_802EBBC8(arg0);
        func_8032D51C(0);
        if (D_8034F164 != 0) {
            return 2;
        }
        if (sp50 != 0) {
            func_80344258(0);
        }
        return 0;
    }
    if (sp6C->veh == VEHICLE_CANNONBALL) {
        return cannonFrame802D7B7C(arg0);
    }
    proxAnimUpdate();
    level_8030BD20();
    env_802E15F0();
    func_802F89A0(D_80362E88);
    windObjFrameUpdate();

    switch (sp6C->veh) {
    case VEHICLE_HANG_GLIDER:
        D_803676F0 = (HangGliderData*)sp6C->vehicleData;
        hangGliderMovementFrame(D_803676F0, arg0->state);
        switch (D_803676F0->unk8C) {
        case 0: sp6B = 1; break;
        case 1: sp6B = 2; break;
        case 2: sp6B = 3; break;
        case 3: sp6B = 4; break;
        case 4: sp6B = 5; break;
        }
        func_802EDAF0(sp6C, &D_803676F0->unk10, D_803676F0->unk10.m[3][2], D_803676F0->unk1B0, sp6C->unk24, 1.0f, D_803676F0->unk8, D_803676F0->unk4,
                      D_803676F0->unk8D, D_803676F0->unkE8, sp6B);
        break;
    case VEHICLE_GYROCOPTER:
        D_803676F4 = (GyrocopterData*)sp6C->vehicleData;
        gyrocopterMovementFrame(D_803676F4, arg0->state);
        switch (D_803676F4->unkC0) {
        case 0: sp6B = 1; break;
        case 1: sp6B = 2; break;
        case 2: sp6B = 3; break;
        case 3: sp6B = 4; break;
        case 4: sp6B = (D_803676F4->unk5F == 0) ? 2 : 5; break;
        }
        func_802EDAF0(sp6C, &D_803676F4->unk10, D_803676F4->unk10.m[3][2], D_803676F4->unk1A8, D_803676F4->unk54, D_803676F4->fuel, D_803676F4->elapsedTime,
                      D_803676F4->unk4, D_803676F4->unkC1, D_803676F4->unkD0, sp6B);
        if (sp6B == 5) {
            sp6C->unkA = 5;
        }
        break;
    case VEHICLE_ROCKET_BELT:
        D_803676F8 = sp6C->vehicleData;
        rocketBeltMovementFrame(D_803676F8, arg0->state);
        switch (D_803676F8->unk90) {
        case 0: sp6B = 1; break;
        case 1: sp6B = 1; break;
        case 2: sp6B = 3; break;
        case 3: sp6B = 4; break;
        case 4: sp6B = 5; break;
        }
        func_802EDAF0(sp6C, &D_803676F8->unk10, D_803676F8->unk10.m[3][2], D_803676F8->unk1F4, D_803676F8->unk114, D_803676F8->unkF8, D_803676F8->unk8,
                      D_803676F8->unk4, D_803676F8->unk91, D_803676F8->unkE8, sp6B);
        break;
    case VEHICLE_SKY_DIVING:
        D_80367700 = (SkyDivingData*)sp6C->vehicleData;
        skydivingMovementFrame(D_80367700, arg0->state);
        switch (D_80367700->unk70) {
        case 0: sp6B = 1; break;
        case 1: sp6B = 1; break;
        case 4: sp6B = 1; break;
        case 5: sp6B = 1; break;
        case 2: sp6B = 5; break;
        case 3: sp6B = 4; break;
        }
        func_802EDAF0(sp6C, &D_80367700->unk10, D_80367700->unk10.m[3][2], D_80367700->unk16C, D_80367700->unk2C4, 1.0f, D_80367700->unk8, D_80367700->unk4, 0,
                      D_80367700->unkB8, sp6B);
        break;
    case VEHICLE_JUMBLE_HOPPER:
        D_80367708 = (JumbleHopperData*)sp6C->vehicleData;
        jumbleHopperMovementFrame(D_80367708, arg0->state);
        sp6B = (D_80367708->unk4C == 0xA) ? 5 : 1;
        func_802EDAF0(sp6C, &D_80367708->unk74, D_80367708->unk74.m[3][2], D_80367708->unk180, 0.0f, 1.0f, D_80367708->unk8, D_80367708->unk4, 0,
                      D_80367708->unk4F, sp6B);
        break;
    case VEHICLE_BIRDMAN:
        D_80367704 = (BirdmanData*)sp6C->vehicleData;
        birdMovementFrame(D_80367704, arg0->state);
        switch (D_80367704->unk104) {
        case 0: sp6B = 1; break;
        case 3: sp6B = 5; break;
        case 1: sp6B = 3; break;
        case 2: sp6B = 4; break;
        }
        func_802EDAF0(sp6C, &D_80367704->unk10, D_80367704->unk10.m[3][2], D_80367704->unk224, 0.0f, 1.0f, D_80367704->unk8, D_80367704->unk4, 0,
                      D_80367704->unk15C, sp6B);
        break;
    }
    if (sp6C->unkA == 5) {
        gameState = GAME_STATE_RESULTS;
    }

    switch (sp6C->unk7C) {
    case 1:
        if ((D_8034F850 - sp6C->unk80) >= 1.0f) {
            hud_8031DAA8(1, 2.5f);
            sp6C->unk7C = 2;
        }
        break;
    case 2:
        if ((D_8034F850 - sp6C->unk80) >= 3.5f) {
            sp6C->unk7C = 3;
        }
        break;
    case 3:
        if ((D_8034F850 - sp6C->unk80) >= 4.0f) {
            hud_8031DAA8(2, 0.5f);
            sp6C->unk7C = 4;
        }
        break;
    case 4:
        if ((D_8034F850 - sp6C->unk80) >= 4.5f) {
            gameState = GAME_STATE_RESULTS;
        }
        break;
    case 5:
        gameState = GAME_STATE_RESULTS;
        break;
    }
    uvEventPost(0x16, 0);
    if (taskFrameUpdate(&sp6C->unk2C, sp6C->unk20) == 1) {
        gameState = GAME_STATE_RESULTS;
    }
    func_8033F6F8(&sp6C->unk2C, &sp6C->unk2C);
    uvGfxBegin();
    func_8034B624(sp6C->unk70);
    uvGfxEnd();
    func_80313D74();
    // pause menu
    if ((demoButtonPress(arg0->unk9C, START_BUTTON) != 0) && (demoButtonCheck(arg0->unk9C, A_BUTTON) == 0)) {
        if ((sp6C->unkA != 3) && (sp6C->unkA != 4)) {
            sp40 = (GyrocopterData*)sp6C->vehicleData;
            if (sp6C->veh == VEHICLE_GYROCOPTER) {
                sp4C = sp40->usingFuel;
                sp48 = sp40->unkE8;
                sp44 = sp40->unkF0;
                sp40->usingFuel = FALSE;
                sp40->unkE8 = 0.0f;
                sp40->unkF0 = 0.0f;
                func_802F50CC(sp40);
            }
            uvEventPost(0x12, 0);
            sp5C = D_8034F850;
            sndSetMusicState(MUS_STATE_PAUSE_MENU);

            switch (func_8032CF28(arg0)) {
            case 0:
                break;
            case 1:
                uvEventPost(0x17, 0);
                func_8032CC44(arg0);
                uvEventPost(0x18, 0);
                break;
            case 3:
                func_8032D51C(0);
                func_802ECE94(arg0);
                if (sp6C->unk7B == 0) {
                    D_8037DC84 = 1;
                }
                if (sp6C->unk7B != 0) {
                    gameState = GAME_STATE_VEHICLE_CLASS_SELECT;
                } else {
                    gameState = GAME_STATE_TEST_DETAILS;
                }
                sp6C->unk7B = 0;
                break;
            case 2:
                func_8032D51C(0);
                func_8033E3A8(1);
                if (sp6C->veh == VEHICLE_HANG_GLIDER) {
                    func_802F03C4(sp6C->vehicleData);
                }
                break;
            }
            sndSetMusicState(MUS_STATE_PAUSE_EXIT);
            D_8034F850 = sp5C;
            uvEventPost(0x13, 0);
            if (sp6C->veh == VEHICLE_GYROCOPTER) {
                sp40->usingFuel = sp4C;
                sp40->unkE8 = sp48;
                sp40->unkF0 = sp44;
                func_802F50CC(sp40);
            }
        }
    }
    taskGet_80345CC0(&sp64, &sp60);
    if ((sp64 > 0.0f) && (sp64 < D_8034F850) && (arg0->unkA0 != 0)) {
        if ((sp6C->unkA != 3) && (sp6C->unkA != 4)) {
            hudText_8031D8E0(EU_TEXT_LAND_NOW, 1.5f, 8.0f);
            sndPlaySfx(SFX_UI_HUD_CHIME);
            taskDeinit();
            arg0->unkA0 = 0;
        }
    }
    if ((sp60 > 0.0f) && (sp60 < D_8034F850)) {
        gameState = GAME_STATE_RESULTS;
        arg0->unkA1 = 1;
    }
    return gameState;
}

// ---------------------------------------------------------------------------
//  6. Native EU Title Screen Menu: add localized "2 Players / 2 Spieler / 2 Joueurs"
// ---------------------------------------------------------------------------
typedef struct {
    s32 unk0;
    s32 unk4;
    s32 unk8;
    s32 unkC;
    s32 unk10;
    s32 unk14;
    s32 unk18;
    s32 unk1C;
    s32 unk20;
    s32 unk24;
    s32 unk28;
    Mtx4F unk2C;
    Mtx4F unk6C;
    Mtx4F unkAC;
    Mtx4F unkEC;
    Mtx4F unk12C;
    Mtx4F unk16C;
    Mtx4F unk1AC;
    Mtx4F unk1EC;
    f32 unk22C;
    f32 unk230;
    f32 unk234;
    f32 unk238;
    f32 unk23C;
    Unk8037DCA0* unk240[6];
    u16 modelIds[6];
    u8 unk264;
    u8 unk265;
    u8 unk266;
} TitleScreenState;

extern u8 D_80350690;
extern s32 D_80350694;
extern TitleScreenState* D_80378CE0;
extern f32 D_80378CE4;

extern void func_80342D2C(void);
extern void func_803433A4(void);
extern void func_80343B5C(void);
extern void func_80343C44(void);
extern void func_80343E84(void);
extern void func_8034411C(void);

// EU Font 6 bold glyph codes (verified directly from EU ROM text tables):
// '0'-'9' = 0x70..0x79, 'A'-'Z' = 0x7A..0x93, 'a'-'z' = 0x94..0xAD, ' ' = 0x42
#define EU_BOLD_D(d) (0x0070 + ((d) - '0'))
#define EU_BOLD_U(c) (0x007A + ((c) - 'A'))
#define EU_BOLD_L(c) (0x0094 + ((c) - 'a'))
#define EU_SPACE     0x0042

static s16 sTitle2P_EN[] = {
    EU_BOLD_D('2'), EU_SPACE,
    EU_BOLD_U('P'), EU_BOLD_L('l'), EU_BOLD_L('a'), EU_BOLD_L('y'),
    EU_BOLD_L('e'), EU_BOLD_L('r'), EU_BOLD_L('s'),
    0x0FFE, -1
};

static s16 sTitle2P_DE[] = {
    EU_BOLD_D('2'), EU_SPACE,
    EU_BOLD_U('S'), EU_BOLD_L('p'), EU_BOLD_L('i'), EU_BOLD_L('e'),
    EU_BOLD_L('l'), EU_BOLD_L('e'), EU_BOLD_L('r'),
    0x0FFE, -1
};

static s16 sTitle2P_FR[] = {
    EU_BOLD_D('2'), EU_SPACE,
    EU_BOLD_U('J'), EU_BOLD_L('o'), EU_BOLD_L('u'), EU_BOLD_L('e'),
    EU_BOLD_L('u'), EU_BOLD_L('r'), EU_BOLD_L('s'),
    0x0FFE, -1
};

static s16 sTitleOnline_EN[] = {
    EU_BOLD_U('O'), EU_BOLD_L('n'), EU_BOLD_L('l'), EU_BOLD_L('i'),
    EU_BOLD_L('n'), EU_BOLD_L('e'),
    0x0FFE, -1
};

static s16 sTitleOnline_FR[] = {
    EU_BOLD_U('E'), EU_BOLD_L('n'), EU_SPACE,
    EU_BOLD_L('l'), EU_BOLD_L('i'), EU_BOLD_L('g'), EU_BOLD_L('n'), EU_BOLD_L('e'),
    0x0FFE, -1
};

// GAMESTART, 2P, ONLINE, FREE PLAY, OPTION (the middle three get own labels)
static s32 sEuTitleMenuIds[5] = { 0x1A3, 0x1A3, 0x1A3, 0x1A3, 0x21 };
static s16 sTitleFreePlay[20];

static s16* selectEuTitle2PLabel(void) {
    s16* opt = textGetDataByIdx(0x21);
    s16* start = textGetDataByIdx(0x1A3);
    // German "Optionen" has 'e' (0x98) at index 6; EN/FR "Option" ends at index 6 (0xFFE)
    if (opt != NULL && opt[6] == EU_BOLD_L('e')) {
        return sTitle2P_DE;
    }
    // French "Commencer" starts with 'C' (0x7C)
    if (start != NULL && start[0] == EU_BOLD_U('C')) {
        return sTitle2P_FR;
    }
    return sTitle2P_EN;
}

static s16* selectEuTitleOnlineLabel(void) {
    s16* start = textGetDataByIdx(0x1A3);
    if (start != NULL && start[0] == EU_BOLD_U('C')) {
        return sTitleOnline_FR;
    }
    return sTitleOnline_EN;
}

s32 splitUiLanguage(void) {
    s16* label = selectEuTitle2PLabel();

    if (label == sTitle2P_DE) {
        return UI_LANG_DE;
    }
    if (label == sTitle2P_FR) {
        return UI_LANG_FR;
    }
    return UI_LANG_EN;
}

RECOMP_PATCH void func_803427FC(void) {
    Mtx4F sp58;
    Camera* camera;
    s32 musicId;
    s32 fromFreePlay = freeplayOnTitleLoad();

    pw64_split_pads(0);

    D_80378CE0 = (TitleScreenState*)_uvMemAllocAlign8(sizeof(TitleScreenState));
    uvMemSet(D_80378CE0, 0, sizeof(TitleScreenState));
    // Exact EU title screen sprites & positions (verified from eu/thermic64.eu.elf)
    uvSprtProps(1,
        SPRT_PROP_ENABLED(TRUE),
        SPRT_PROP_POS(33, 150),
        SPRT_PROP_BLIT(0x13),
        SPRT_PROP_FAST_COPY(0),
        SPRT_PROP_TRANSPARENT(1),
        SPRT_PROP_END
    );
    uvSprtProps(3,
        SPRT_PROP_ENABLED(TRUE),
        SPRT_PROP_POS(270, 213),
        SPRT_PROP_BLIT(0x14),
        SPRT_PROP_END
    );
    uvSprtProps(4,
        SPRT_PROP_ENABLED(TRUE),
        SPRT_PROP_POS(33, 30),
        SPRT_PROP_BLIT(0x28),
        SPRT_PROP_END
    );

    camera = D_80362690->unkC[D_80362690->unk9C].unk70;
    uvChan_80204BD4(camera->unk22C, 1, 1.0f);
    uvChan_80204A8C(camera->unk22C, 1);
    uvChanEnv(camera->unk22C, 0x17);
    uvChan_80204C94(camera->unk22C, -0.8469626f, 0.8469626f, -0.5f, 0.5f, 1.0f, 4000.0f);
    uvChan_80204AB0(camera->unk22C, 1, func_8034B6F8);
    D_80378CE0->unk14 = spathLoadFile(0x43);
    D_80378CE0->unk18 = spathLoadFile(0x44);
    D_80378CE0->unk1C = spathLoadFile(0x45);
    D_80378CE0->unk20 = spathLoadFile(0x46);
    D_80378CE0->unk24 = spathLoadFile(0x47);
    uvMat4SetIdentity(&camera->unk108);
    spathUpdate(&camera->unk108, D_80378CE0->unk14, 0, 1.0f);
    spathUpdate(&D_80378CE0->unk2C, D_80378CE0->unk18, 0, 1.0f);
    spathUpdate(&D_80378CE0->unk6C, D_80378CE0->unk18, 0, 1.0f);
    spathUpdate(&D_80378CE0->unkAC, D_80378CE0->unk18, 0, 1.0f);
    spathUpdate(&D_80378CE0->unkEC, D_80378CE0->unk18, 0, 1.0f);
    D_80378CE0->unk0 = uvDobjAllocIdx();
    uvDobjModel(D_80378CE0->unk0, MODEL_CRESCENT_ISLAND_LOW_POLY);
    uvMat4SetIdentity(&sp58);
    uvDobjPosm(D_80378CE0->unk0, 0, &sp58);
    D_80378CE0->unk4 = uvDobjAllocIdx();
    uvDobjModel(D_80378CE0->unk4, MODEL_PILOTWINGS_LOGO_FEATHER);
    uvDobjPosm(D_80378CE0->unk4, 0, &D_80378CE0->unk2C);
    uvDobjState(D_80378CE0->unk4, 2);
    D_80378CE0->unk8 = uvDobjAllocIdx();
    uvDobjModel(D_80378CE0->unk8, MODEL_PILOTWINGS_3D_LOGO);
    uvDobjPosm(D_80378CE0->unk8, 0, &D_80378CE0->unk6C);
    uvDobjState(D_80378CE0->unk8, 2);
    D_80378CE0->unkC = uvDobjAllocIdx();
    uvDobjModel(D_80378CE0->unkC, MODEL_PILOTWINGS_LOGO_SIX);
    uvDobjPosm(D_80378CE0->unkC, 0, &D_80378CE0->unkAC);
    uvDobjState(D_80378CE0->unkC, 2);
    D_80378CE0->unk10 = uvDobjAllocIdx();
    uvDobjModel(D_80378CE0->unk10, MODEL_PILOTWINGS_LOGO_FOUR);
    uvDobjPosm(D_80378CE0->unk10, 0, &D_80378CE0->unkEC);
    uvDobjState(D_80378CE0->unk10, 2);

    // 5-item main menu: Start / 2 Players / Online / Free Play / Option
    menuCreateItems(102, 30, 6, 1.0f, 1.0f, sEuTitleMenuIds, 5);
    menuSetItem(1, selectEuTitle2PLabel());
    menuSetItem(2, selectEuTitleOnlineLabel());
    {
        s32 lang = splitUiLanguage();
        splitEncodeBold((lang == UI_LANG_DE) ? "Freies Spiel" : (lang == UI_LANG_FR) ? "Vol libre" : "Free Play",
                        sTitleFreePlay, 16);
        menuSetItem(3, sTitleFreePlay);
    }
    if (fromFreePlay) {
        menu_8030B69C(3);
    } else if (pw64_online_mode() != ONLINE_ROLE_OFFLINE) {
        menu_8030B69C(2);
    } else if (pw64_split_enabled()) {
        menu_8030B69C(1);
    }
    menuUtilSetColors(MENU_COLOR_SELECTED, 0xFF, 0xFF, 0);
    menuUtilSetColors(MENU_COLOR_ITEM, 0xFF, 0xFF, 0xFF);
    menuUtilSetColors(MENU_COLOR_GRAPHICS, 0xFF, 0xFF, 0);

    D_80378CE0->unk265 = D_80350690;
    D_80378CE0->unk266 = D_80350690;
    uvaSeqSetTempo(110.0f);
    if (D_80350690 != 0) {
        D_80378CE0->unk23C = -0.5236f;
        musicId = 0;
        D_80378CE0->unk22C = 0.0f;
        D_80378CE0->unk28 = 1;
    } else {
        D_80378CE0->unk23C = -0.17453f;
        D_80378CE0->unk22C = 16.65f;
        D_80378CE0->unk28 = 7;
        func_80344258(1);
        musicId = 1;
    }
    if (musicId != gCurrentMusicId) {
        sndSetMusic(musicId);
        sndSetMusicState(MUS_STATE_PLAY_SEQ);
        func_8033FA88(0.75f);
        func_8033FCD0(0xFFU);
    }
}

RECOMP_PATCH s32 func_80343550(void) {
    s32 temp_v0;
    s32 gameState;

    gameState = GAME_STATE_TITLE;
    func_80313D74();
    if (D_80350694 != 0 && D_80378CE0->unk28 < 7) {
        demo_80323020();
        if (demoButtonPress(D_80362690->unk9C, A_BUTTON | B_BUTTON | START_BUTTON) != 0) {
            if (demoButtonPress(D_80362690->unk9C, A_BUTTON | START_BUTTON) != 0) {
                sndPlaySfx(SFX_UI_CONFIRM);
            } else if (demoButtonPress(D_80362690->unk9C, B_BUTTON) != 0) {
                sndPlaySfx(SFX_UI_CANCEL);
            }
            if (D_80378CE0->unk264 != 0) {
                gameState = GAME_STATE_FILE_MENU;
            } else {
                D_80378CE0->unk264 = 1;
                D_80378CE0->unk23C = -0.17453f;
                D_80378CE0->unk22C = 16.65f;
                D_80378CE0->unk28 = 7;
                func_803433A4();
                if (gCurrentMusicId != 1) {
                    sndSetMusicState(MUS_STATE_STOP_SEQ);
                    sndSetMusic(BGM_THEME_LOOP);
                    sndSetMusicState(MUS_STATE_PLAY_SEQ);
                }
                D_80378CE0->unk265 = 0;
                D_80378CE0->unk266 = 0;
            }
        }
    }

    switch (D_80378CE0->unk28) {
    case 1:
        if (D_80378CE0->unk22C > 4.65f) {
            D_80378CE0->unk28 = 2;
        }
        break;
    case 2:
        func_80342D2C();
        D_80378CE0->unk234 = D_80378CE0->unk22C;
        D_80378CE0->unk28 = 3;
        D_80378CE0->unk23C = -0.17453f;
        break;
    case 3:
        if (D_80378CE0->unk22C > 9.65f) {
            D_80378CE0->unk28 = 4;
            break;
        }
        break;
    case 4:
        func_803433A4();
        D_80378CE0->unk238 = D_80378CE0->unk22C;
        D_80378CE0->unk28 = 5;
        break;
    case 5:
        if (D_80378CE0->unk22C > 14.65f) {
            D_80378CE0->unk28 = 6;
            break;
        }
        break;
    case 6:
        D_80378CE0->unk28 = 7;
        D_80378CE0->unk230 = D_80378CE0->unk22C;
        break;
    case 8:
        if (uvClkGetSec(UV_CLKID_APP) >= 1.0) {
            gameState = GAME_STATE_FILE_MENU;
        }
        break;
    }
    if (D_80378CE0->unk28 > 0) {
        func_80343B5C();
    }
    if (D_80378CE0->unk28 == 3) {
        func_80343C44();
    }
    if (D_80378CE0->unk28 >= 5) {
        func_80343E84();
    }
    if (D_80378CE0->unk28 >= 7) {
        func_8034411C();
    }
    if (D_80378CE0->unk22C >= 16.65f && D_80378CE0->unk28 != 8 && freeplayTakeReopen()) {
        // "Change" in the pause menu of free play leads straight back here.
        if (freeplayRunSelectScreen()) {
            gameState = GAME_STATE_TEST_SETUP;
        }
        D_80378CE4 = 0.0f;
    } else if (D_80378CE0->unk22C >= 16.65f && D_80378CE0->unk28 != 8) {
        menuUtilSetSoundFlags(MENU_SOUND_CHANGE | MENU_SOUND_SELECT);
        temp_v0 = menuCheckInputs();
        if (temp_v0 == -3) {
            D_80378CE0->unk22C = 16.65f;
            D_80378CE4 = 0.0f;
        }
        switch (temp_v0) {
        case 0: // 1P Start
            pw64_online_disconnect();
            pw64_set_split_enabled(0);
            uvClkReset(UV_CLKID_APP);
            D_80378CE0->unk28 = 8;
            break;
        case 1: // 2P Split-Screen
            pw64_online_disconnect();
            pw64_set_split_enabled(1);
            uvClkReset(UV_CLKID_APP);
            D_80378CE0->unk28 = 8;
            break;
        case 2: // Online Multiplayer (6-char lobby code)
            pw64_set_split_enabled(0);
            {
                s32 onlineRes = splitRunOnlineLobbyScreen();
                if (onlineRes == ONLINE_ROLE_HOST) {
                    sOnlineLocalPlayer = 0;
                    sOnlineLaunchSeq = 0;
                    sOnlineLastLaunchSeq = 0;
                    sOnlineMenuActionSeq = 0;
                    uvClkReset(UV_CLKID_APP);
                    D_80378CE0->unk28 = 8;
                } else if (onlineRes == ONLINE_ROLE_GUEST) {
                    sOnlineLocalPlayer = 1;
                    sOnlineLaunchSeq = 0;
                    sOnlineLastLaunchSeq = 0;
                    sOnlineMenuActionSeq = 0;
                    // Guest skips file/vehicle select and goes straight to Pilot Select -> Waiting Room
                    gameState = GAME_STATE_PILOT_SELECT;
                }
            }
            break;
        case 3: // Free play
            pw64_online_disconnect();
            pw64_set_split_enabled(0);
            if (freeplayRunSelectScreen()) {
                gameState = GAME_STATE_TEST_SETUP;
            }
            D_80378CE4 = 0.0f;
            break;
        case 4: // Options
            gameState = GAME_STATE_OPTIONS;
            break;
        case -1:
            break;
        }
    }
    D_80378CE0->unk22C += D_8034F854;
    return gameState;
}

RECOMP_PATCH void introSceneRunner(void) {
    Camera* camera = D_80362690->unkC[D_80362690->unk9C].unk70;
    s32 sp30;

    uvChan_80204FC4(camera->unk22C);
    if (D_80378CE0->unk28 < 7) {
        return;
    }

    uvSprtDraw(1);
    uvSprtDraw(3);
    if ((D_80378CE0->unk22C - D_80378CE0->unk230) <= 2.0f) {
        sp30 = (s32)(((D_80378CE0->unk22C - D_80378CE0->unk230) * 80.0f) + 0.5f) * (1.0f / 2.0f);
        if (sp30 < 0) {
            sp30 = 0;
        }
        if (sp30 > 0x50) {
            sp30 = 0x50;
        }
    } else {
        sp30 = 0x50;
    }

    screenDrawBoxSetup();
    screenDrawBox(25, 18, 290, 34, 0, 0, 0, sp30);
    screenDrawBox(97, 44, 230, 134, 0, 0, 0, sp30);
    func_802DFA18();
    if (D_80378CE0->unk22C >= 16.65f) {
        menuRender();
    }

    uvFontGenDlist();
    uvSprtDraw(4);
}

// ---------------------------------------------------------------------------
//  9. Phase 3b: Skydiving per-channel cloud transition (verified EU level IDs)
// ---------------------------------------------------------------------------
RECOMP_PATCH void skydivingBelow(SkyDivingData* sdData) {
    s32 envId;
    s32 i;
    u16 terra = sdData->unk310;
    s32 loadLevel = (!gSplitActive) || (!sSkyBelowLoaded);

    camera_802D45C4(sdData->camera, sdData->unk58);
    sdData->unk160.x = 0.0f;
    sdData->unk160.y = 0.0f;
    sdData->unk160.z = 0.0f;
    sdData->unk10.m[3][2] = 1000.0f;
    uvChanTerra(sdData->camera->unk22C, terra);

    // Exact EU uvLevelAppend file IDs (verified from eu/thermic64.eu.elf @ 0x803353F8)
    if (terra == 3) {
        if (loadLevel) {
            uvLevelAppend(0xAE);
        }
        envId = 0x0D;
    } else if (terra == 1) {
        if (loadLevel) {
            uvLevelAppend(0xA9);
        }
        envId = 0x08;
    } else if (terra == 7) {
        if (loadLevel) {
            uvLevelAppend(0xB4);
        }
        envId = 0x13;
    } else if (terra == 0) {
        if (loadLevel) {
            uvLevelAppend(0xA4);
        }
        envId = 0x03;
    } else {
        _uvDebugPrintf("sdive_below: undefined environment\n");
        envId = 0xFFFF;
    }

    if (envId != 0xFFFF) {
        uvChanEnv(sdData->camera->unk22C, envId);
    }

    for (i = 0; i < 3; i++) {
        if (D_80371970[i].unk0 != 0xFFFF) {
            uvDobjModel(D_80371970[i].unk0, 0xFFFF);
            D_80371970[i].unk0 = 0xFFFF;
        }
        if (sdData->shadowObjId != 0xFFFF) {
            uvDobjModel(sdData->shadowObjId, 0xFFFF);
        }
    }

    sdData->unk258 = 0;
    sdData->unk264 = sdData->unk10.m[3][2] * 0.05f;
    if (loadLevel) {
        D_80362690->terraId = terra;
        padsLoad();
        level_8030B868();
        sSkyBelowLoaded = 1;
    }
    hud_8031A378();

    if (D_80371960 != 0x32) {
        for (i = 0; i < 3; i++) {
            hud_8031A8E0(D_80371970[i].unk70);
        }
    }
}

// ---------------------------------------------------------------------------
//  10. Phase 3b: Simultaneous 2-Player Split-Screen Cannonball
// ---------------------------------------------------------------------------
static void splitCannonPlaceP2(CannonballData* cb, Camera* cam) {
    uvMat4LocalTranslate(&cb->unk58, 4.0f, 0.0f, 0.0f);
    uvDobjPosm(cb->unk54, 0, &cb->unk58);
    uvMat4Copy(&cb->unk14, &cb->unk58);
    uvDobjPosm(cb->objId, 0, &cb->unk14);
    camera_802D4ECC(cam, &cb->unk14);
}

static void splitCannonScorePlayer(s32 p, Unk80362690_Unk0* slot, CannonballData* cb) {
    Unk80364210* res;
    u8 hit = (cb->unkD5 == 2) ? 1 : 0;
    s32 points;

    res = func_8032BE10();
    if (hit) {
        res->unk0 = cb->unk4;
        func_8032B560(slot->unk74, slot->cls, slot->test, slot->veh);
        points = slot->unk74->unk40[slot->cls].unk0[slot->test][slot->veh].unk4;
        if ((D_80359A88[cb->unkC] < points) || (points == 0x7F)) {
            D_80359A88[cb->unkC] = points;
        }
        slot->unk74->unk40[slot->cls].unk0[slot->test][slot->veh].unk4 = D_80359A88[cb->unkC];
    } else {
        if (slot->unk74->unk40[slot->cls].unk0[slot->test][slot->veh].unk4 == 0x7F) {
            slot->unk74->unk40[slot->cls].unk0[slot->test][slot->veh].unk4 = 0;
        }
        points = 0;
    }

    if (p >= 0 && p < 2 && cb->unkC < 4) {
        s32 i;
        s32 sum = 0;
        if (points > sSplitStats[p].cannonPts[cb->unkC]) {
            sSplitStats[p].cannonPts[cb->unkC] = (s16)points;
        }
        for (i = 0; i < 4; i++) {
            sum += sSplitStats[p].cannonPts[i];
        }
        sSplitStats[p].cannonTotal = (s16)sum;
        sSplitStats[p].totalScore = (s16)(sum > 100 ? 100 : sum);
        if (hit) {
            sSplitStats[p].targetsHit++;
        }
    }

    if (!hit) {
        hudText_8031D8E0(EU_TEXT_C_MISS, 2.5f, 8.0f);
    } else {
        textFmtIntAt(textGetDataByIdx(EU_TEXT_C_POINTS), points, 2, 0);
        hudText_8031D8E0(EU_TEXT_C_POINTS, 2.5f, 8.0f);
        if (points == 25) {
            hudWarningText(EU_TEXT_C_PERFECT, 2.5f, 8.0f);
            sndPlaySfx(SFX_GOAL_GONG);
        } else {
            sndPlaySfx(0x36);
        }
    }
}

RECOMP_PATCH s32 cannonLoad802D77D8(Unk80362690* arg0, CannonballData* cbData) {
    s32 i;
    Mtx4F sp3C;
    Unk80362690_Unk0* temp_s1;
    s32 wantSplit;
    s32 onlineRole;

    temp_s1 = &arg0->unkC[arg0->unk9C];
    gSplitActive = 0;
    pw64_split_pads(0);
    gOnlineActive = 0;
    gSplitRenderPlayer = -1;
    sSplitResultsPending = 0;
    sPlayerDone[0] = 0;
    sPlayerDone[1] = 0;
    sCannonLandTimer = 0.0f;

    if (temp_s1->test == 0) {
        D_80359AAC = levelGetTotalPoints(temp_s1->unk74, temp_s1->cls, temp_s1->veh);
        D_80359AA8 = 0;
        for (i = 0; i < 4; i++) {
            D_80359A98[i] = testGetPointCount(temp_s1->unk74, temp_s1->cls, i, temp_s1->veh);
            temp_s1->unk74->unk40[temp_s1->cls].unk0[i][temp_s1->veh].unk2C = 0x7F;
            temp_s1->unk74->unk40[temp_s1->cls].unk0[i][temp_s1->veh].unk4 = 0x7F;
        }
    }

    envSoundInit();
    sndSetMusicState(MUS_STATE_STOP_SEQ);
    hud_8031DAA8(0, 0.0f);
    temp_s1->test = 0;
    proxAnimDispatchInit();
    taskInitTest(temp_s1->cls, temp_s1->veh, temp_s1->test, &arg0->map, &arg0->terraId, &arg0->envId);

    onlineRole = pw64_online_mode();
    wantSplit = ((onlineRole != ONLINE_ROLE_OFFLINE) || pw64_split_enabled()) && !arg0->unkA4 && (arg0->unkA2 == 0);
    if (wantSplit) {
        splitEnsurePilots(temp_s1->pilot);
        if (onlineRole != ONLINE_ROLE_OFFLINE) {
            splitSyncOnlineLaunch(temp_s1);
        }
        temp_s1->pilot = sSplitPilot[0];
        levelLoad(arg0->map, (u8)sSplitPilot[0], temp_s1->veh, 1);
        if (sSplitPilot[1] != sSplitPilot[0]) {
            levelComputeAppend((u8)sSplitPilot[1], temp_s1->veh);
        }
        splitResetStats(temp_s1->veh, temp_s1->cls, temp_s1->test);
    } else {
        levelLoad(arg0->map, temp_s1->pilot, temp_s1->veh, 1);
    }

    hudInit();
    hud_8031A2CC();
    taskLoad();
    windObjLoad();
    uvChanTerra(temp_s1->unk70->unk22C, arg0->terraId);
    uvEnvFunc(arg0->envId, 0, env_802E0CF0);

    if (wantSplit) {
        s32 p;

        pw64_players_sync();
        for (p = 0; p < 2; p++) {
            CannonballData* cb;

            pw64_player_switch(p);
            temp_s1 = &arg0->unkC[0];
            temp_s1->pilot = sSplitPilot[p];
            if (p == 0) {
                temp_s1->vehicleData = D_80362748[0];
                temp_s1->unk70 = &D_80362E88[0];
                temp_s1->unk74 = &D_80364210[0];
            } else {
                temp_s1->vehicleData = sP2VehicleData;
                temp_s1->unk70 = &sP2Camera;
                temp_s1->unk74 = &sP2Results;
            }
            func_8034B5E0((u8)p, temp_s1->unk70);
            uvChanTerra((u8)p, arg0->terraId);
            uvChanEnv((u8)p, arg0->envId);

            for (i = 0; i < 4; i++) {
                if (p == 1) {
                    temp_s1->unk74->unk40[temp_s1->cls].unk0[i][temp_s1->veh].unk2C = 0x7F;
                }
                temp_s1->unk74->unk40[temp_s1->cls].unk0[i][temp_s1->veh].unk4 = 0x7F;
                D_80359A88[i] = 0;
            }

            cb = (CannonballData*)temp_s1->vehicleData;
            D_803676FC = cb;
            cannonLoadLevel(0, temp_s1->pilot, cb, temp_s1->unk70);
            cannonLevelEnterLeave(cb);
            cb->unkC = 0;
            cb->unkE = 0;
            applySplitViewport(temp_s1->unk70, p);
            if (p == 1) {
                splitCannonPlaceP2(cb, temp_s1->unk70);
            }
            uvMat4Copy(&sp3C, &cb->unk14);
            uvMat4RotateAxis(&sp3C, 1.5707961f, 'x');
            func_802EDD9C(temp_s1, &sp3C);
            hudInit();
            hud_8031A2CC();
            camera_802D4DE8(temp_s1->unk70, 0);
            func_8032B508(temp_s1->unk74);
            D_80359A84 = 0;
            hudWarningText(EU_TEXT_CANON_1, 1.5f, 8.0f);
        }

        if (onlineRole != ONLINE_ROLE_OFFLINE) {
            sOnlineLocalPlayer = (onlineRole == ONLINE_ROLE_HOST) ? 0 : 1;
            gOnlineActive = 1;
            gSplitActive = 1;
            gSplitRenderPlayer = -1;
            uvChan_80204A8C((u8)(1 - sOnlineLocalPlayer), 0);
            pw64_player_switch(sOnlineLocalPlayer);
            uvChan_80204A8C((u8)sOnlineLocalPlayer, 3);
            restoreFullViewport(arg0->unkC[0].unk70);
        } else {
            pw64_player_switch(0);
            gOnlineActive = 0;
            gSplitActive = 1;
            pw64_split_pads(1); // two players on this machine
        }
        sSplitPlayerValid[0] = 0;
        sSplitPlayerValid[1] = 0;
        sSplitCollCooldown = 0.0f;
        func_80313E0C(0.0f);
        fdrSetBlen(1.0f);
        fdr_802E68B0(1);
        sndSetMusic(BGM_CANNONBALL);
        sndSetMusicState(MUS_STATE_PLAY_SEQ);
        func_8033FCD0(VEHICLE_CANNONBALL);
        uvEventPost(0xB, 0);
        return GAME_STATE_TEST_UPDATE;
    }

    // ---- Original single-player path ----
    func_8034B5E0(temp_s1->unk70->unk22C, temp_s1->unk70);
    for (i = 0; i < 4; i++) {
        temp_s1->unk74->unk40[temp_s1->cls].unk0[i][temp_s1->veh].unk4 = 0x7F;
    }
    temp_s1->vehicleData = cbData;
    cannonLoadLevel(arg0->unk9C, temp_s1->pilot, cbData, temp_s1->unk70);
    cannonLevelEnterLeave(cbData);
    cbData->unkC = 0;
    cbData->unkE = 0;
    for (i = 0; i < 4; i++) {
        D_80359A88[i] = 0;
    }
    uvMat4Copy(&sp3C, &cbData->unk14);
    uvMat4RotateAxis(&sp3C, 1.5707961f, 'x');
    func_802EDD9C(temp_s1, &sp3C);
    camera_802D4DE8(temp_s1->unk70, 0);
    func_8032B508(temp_s1->unk74);
    func_80313E0C(0.0f);
    fdrSetBlen(1.0f);
    fdr_802E68B0(1);
    sndSetMusic(BGM_CANNONBALL);
    sndSetMusicState(MUS_STATE_PLAY_SEQ);
    func_8033FCD0(temp_s1->veh);
    uvEventPost(0xB, 0);
    D_80359A84 = 0;
    hudWarningText(EU_TEXT_CANON_1, 1.5f, 8.0f);
    return GAME_STATE_TEST_UPDATE;
}

RECOMP_PATCH s32 cannonFrame802D7B7C(Unk80362690* arg0) {
    Unk80362690_Unk0* temp_s0;
    CannonballData* temp_s1;
    Mtx4F sp58;
    f32 sp54;
    s32 sp50;
    s32 temp_v0;
    s32 i;

    if (gSplitActive) {
        s32 p;
        Gfx* savedHead;
        Gfx* subDL;

        sp50 = GAME_STATE_TEST_UPDATE;
        pw64_player_switch(0);
        uvEventPost(0xE, 0);
        env_802E15F0();
        proxAnimUpdate();
        func_80313D74();

        for (p = 0; p < 2; p++) {
            if (gOnlineActive && p != sOnlineLocalPlayer) {
                continue;
            }
            pw64_player_switch(p);
            temp_s0 = &arg0->unkC[0];
            temp_s1 = (CannonballData*)temp_s0->vehicleData;
            D_803676FC = temp_s1;

            if (!sPlayerDone[p]) {
                cannonMovementFrame(temp_s1, arg0->state);
                if (temp_s1->unkD4 != 0) {
                    uvMat4Copy(&sp58, &temp_s1->unk14);
                    uvMat4RotateAxis(&sp58, 1.5707961f, 'x');
                } else {
                    uvMat4Copy(&sp58, &temp_s1->unk58);
                    uvMat4RotateAxis(&sp58, temp_s1->zAxis, 'z');
                    uvMat4RotateAxis(&sp58, temp_s1->xAxis, 'x');
                }
                func_802EDAF0(temp_s0, &sp58, temp_s1->unk120, temp_s1->unk1D0, 0.0f, 1.0f,
                              temp_s1->unk4, temp_s1->unk8, 0, temp_s1->unk11C, 1);
                if (temp_s1->unkD4 == 2) {
                    sPlayerDone[p] = 1;
                    splitCannonScorePlayer(p, temp_s0, temp_s1);
                }
            } else {
                cannonPilotLand(temp_s1);
            }
            func_8033F6F8(&temp_s0->unk70->unk108, &temp_s0->unk2C);
        }

        if (gOnlineActive) {
            splitOnlineApplyRemoteState(arg0, 1 - sOnlineLocalPlayer);
            splitUpdatePlayersAndCollision(arg0);
            uvEventPost(0x16, 0);
            pw64_player_switch(sOnlineLocalPlayer);
            taskFrameUpdate(&arg0->unkC[0].unk2C, arg0->unkC[0].unk20);
            splitOnlineSendLocalState(arg0, sOnlineLocalPlayer);

            uvGfxBegin();
            subDL = sSplitDL[gGfxFbIndex];
            gSPDisplayList(gGfxDisplayListHead++, subDL);
            savedHead = gGfxDisplayListHead;
            gGfxDisplayListHead = subDL;

            pw64_player_switch(sOnlineLocalPlayer);
            gSplitRenderPlayer = -1;
            func_8034B624(arg0->unkC[0].unk70);

            gSPEndDisplayList(gGfxDisplayListHead++);
            gGfxDisplayListHead = savedHead;
            uvGfxEnd();
        } else {
            splitUpdatePlayersAndCollision(arg0);
            uvEventPost(0x16, 0);
            taskFrameUpdate(&arg0->unkC[0].unk2C, arg0->unkC[0].unk20);

            // Render both Cannonball views into extended-RDRAM sub-DL
            uvGfxBegin();
            subDL = sSplitDL[gGfxFbIndex];
            gSPDisplayList(gGfxDisplayListHead++, subDL);
            savedHead = gGfxDisplayListHead;
            gGfxDisplayListHead = subDL;

            for (p = 0; p < 2; p++) {
                pw64_player_switch(p);
                gSplitRenderPlayer = p;
                func_8034B624(arg0->unkC[0].unk70);
                splitRenderDivider();
            }
            gSplitRenderPlayer = -1;

            gSPEndDisplayList(gGfxDisplayListHead++);
            gGfxDisplayListHead = savedHead;
            uvGfxEnd();
        }

        pw64_player_switch(0);
        temp_s0 = &arg0->unkC[0];

        // Pause menu (P1 START)
        if (demoButtonPress(0, START_BUTTON) != 0) {
            gSplitRenderPlayer = -1;
            restoreFullViewport(temp_s0->unk70);
            uvEventPost(0x12, 0);
            sp54 = D_8034F850;
            temp_v0 = func_8032CF28(arg0);
            switch (temp_v0) {
            case 0:
                applySplitViewport(temp_s0->unk70, 0);
                break;
            case 1:
                uvEventPost(0x17, 0);
                func_8032CC44(arg0);
                uvEventPost(0x18, 0);
                applySplitViewport(temp_s0->unk70, 0);
                break;
            case 2:
                func_802ECE94(arg0);
                sp50 = GAME_STATE_TEST_SETUP;
                break;
            case 3:
                D_8037DC84 = 1;
                for (i = 0; i < 4; i++) {
                    temp_s0->unk74->unk40[temp_s0->cls].unk0[i][temp_s0->veh].unk2C = D_80359A98[i];
                    temp_s0->unk74->unk40[temp_s0->cls].unk0[i][temp_s0->veh].unk4 = 0;
                }
                temp_s0->test = 0;
                func_802ECE94(arg0);
                sp50 = GAME_STATE_TEST_DETAILS;
                break;
            }
            D_8034F850 = sp54;
            uvEventPost(0x13, 0);
            if (sp50 != GAME_STATE_TEST_UPDATE) {
                return sp50;
            }
        }

        // Advance shot / target once BOTH players have landed and 3.0s elapsed
        if (sPlayerDone[0] && sPlayerDone[1]) {
            if (sCannonLandTimer == 0.0f) {
                sCannonLandTimer = D_8034F850 + 3.0f;
            }
            if (D_8034F850 >= sCannonLandTimer) {
                CannonballData* cb0 = (CannonballData*)arg0->unkC[0].vehicleData;
                u16 nextShot = cb0->unkE + 1;
                u16 nextTgt = cb0->unkC;

                sCannonLandTimer = 0.0f;
                sPlayerDone[0] = 0;
                sPlayerDone[1] = 0;

                if (nextShot > 2) {
                    nextShot = 0;
                    nextTgt++;
                }

                if (nextTgt >= 4) {
                    // All 4 targets completed: tear down P2, restore P1, enter Cannonball results
                    pw64_player_switch(1);
                    cannonLevelEnterLeave((CannonballData*)arg0->unkC[0].vehicleData);
                    cannonEndTarget((CannonballData*)arg0->unkC[0].vehicleData);
                    hudText_8031D8E0(-1, 0.0f, 0.0f);
                    hudWarningText(-1, 0.0f, 0.0f);
                    uvChan_80204A8C(1, 0);
                    uvChan_80204A8C(0, 3);

                    pw64_player_switch(0);
                    restoreFullViewport(arg0->unkC[0].unk70);
                    gSplitActive = 0;
                    pw64_split_pads(0);
                    gSplitRenderPlayer = -1;
                    sSplitResultsPending = 1;
                    sSplitStats[0].flightTime = D_8034F850;
                    sSplitStats[1].flightTime = D_8034F850;
                    sSplitStats[0].status = SPLIT_STATUS_LANDED_OK;
                    sSplitStats[1].status = SPLIT_STATUS_LANDED_OK;
                    arg0->unkC[0].test = 0;
                    cannonEndAllTgts(cb0);
                    hudText_8031D8E0(-1, 0.0f, 0.0f);
                    hudWarningText(-1, 0.0f, 0.0f);
                    return GAME_STATE_RESULTS_CB;
                } else if (nextTgt != cb0->unkC) {
                    // Next target: reload level & respawn both cannons side-by-side
                    uvEventPost(0x19, 0);
                    envSoundInit();

                    for (p = 1; p >= 0; p--) {
                        pw64_player_switch(p);
                        cannonLevelEnterLeave((CannonballData*)arg0->unkC[0].vehicleData);
                        cannonEndTarget((CannonballData*)arg0->unkC[0].vehicleData);
                    }
                    taskDeinitLevel();
                    windObjDeinit();
                    proxAnimDispatchInit();
                    level_8030BA60();

                    pw64_player_switch(0);
                    temp_s0 = &arg0->unkC[0];
                    temp_s0->test = (u8)nextTgt;
                    taskInitTest(temp_s0->cls, temp_s0->veh, temp_s0->test, &arg0->map, &arg0->terraId, &arg0->envId);
                    levelLoad(arg0->map, (u8)sSplitPilot[0], temp_s0->veh, 1);
                    if (sSplitPilot[1] != sSplitPilot[0]) {
                        levelComputeAppend((u8)sSplitPilot[1], temp_s0->veh);
                    }
                    taskLoad();
                    windObjLoad();
                    uvEnvFunc(arg0->envId, 0, env_802E0CF0);

                    for (p = 0; p < 2; p++) {
                        CannonballData* cb;

                        pw64_player_switch(p);
                        temp_s0 = &arg0->unkC[0];
                        temp_s0->pilot = sSplitPilot[p];
                        temp_s0->test = (u8)nextTgt;
                        cb = (CannonballData*)temp_s0->vehicleData;
                        D_803676FC = cb;
                        uvChanTerra((u8)p, arg0->terraId);
                        uvChanEnv((u8)p, arg0->envId);
                        func_8034B5E0((u8)p, temp_s0->unk70);
                        cannonLoadLevel(0, temp_s0->pilot, cb, temp_s0->unk70);
                        cb->unkE = 0;
                        cb->unkC = nextTgt;
                        cannonLevelEnterLeave(cb);
                        applySplitViewport(temp_s0->unk70, p);
                        if (p == 1) {
                            splitCannonPlaceP2(cb, temp_s0->unk70);
                        }
                        hudInit();
                        hud_8031A2CC();
                        camera_802D4DE8(cb->camera, 0);
                        hudWarningText(EU_TEXT_CANON_1, 1.5f, 8.0f);
                    }
                    pw64_player_switch(0);
                    func_80313E0C(0.0f);
                    sndSetMusic(BGM_CANNONBALL);
                    sndSetMusicState(MUS_STATE_PLAY_SEQ);
                    func_8033FCD0(VEHICLE_CANNONBALL);
                } else {
                    // Same target, next shot (2 or 3)
                    s16 shotText = (nextShot == 1) ? EU_TEXT_CANON_2 : EU_TEXT_CANON_3;

                    for (p = 0; p < 2; p++) {
                        CannonballData* cb;

                        pw64_player_switch(p);
                        temp_s0 = &arg0->unkC[0];
                        cb = (CannonballData*)temp_s0->vehicleData;
                        D_803676FC = cb;
                        cb->unkE = nextShot;
                        cannonLevelEnterLeave(cb);
                        camera_802D4DE8(cb->camera, 0);
                        hudText_8031D8E0(-1, 0.0f, 0.0f);
                        hudWarningText(shotText, 1.5f, 8.0f);
                    }
                    pw64_player_switch(0);
                    func_80313E0C(0.0f);
                    sndSetMusic(BGM_CANNONBALL);
                    sndSetMusicState(MUS_STATE_PLAY_SEQ);
                    func_8033FCD0(VEHICLE_CANNONBALL);
                }
            }
        }
        return sp50;
    }

    // ---- Original single-player path ----
    temp_s0 = &arg0->unkC[arg0->unk9C];
    sp50 = 5;
    uvEventPost(0xE, 0);
    env_802E15F0();
    proxAnimUpdate();
    func_80313D74();
    temp_s1 = (CannonballData*)temp_s0->vehicleData;
    cannonMovementFrame(temp_s1, arg0->state);
    if (temp_s1->unkD4 != 0) {
        uvMat4Copy(&sp58, &temp_s1->unk14);
        uvMat4RotateAxis(&sp58, 1.5707961f, 'x');
    } else {
        uvMat4Copy(&sp58, &temp_s1->unk58);
        uvMat4RotateAxis(&sp58, temp_s1->zAxis, 'z');
        uvMat4RotateAxis(&sp58, temp_s1->xAxis, 'x');
    }
    func_802EDAF0(temp_s0, &sp58, temp_s1->unk120, temp_s1->unk1D0, 0.0f, 1.0f, temp_s1->unk4, temp_s1->unk8, 0, temp_s1->unk11C, 1);
    if (temp_s1->unkD4 == 2) {
        sp50 = 6;
    }
    uvEventPost(0x16, 0);
    taskFrameUpdate(&temp_s0->unk2C, temp_s0->unk20);
    func_8033F6F8(&temp_s0->unk70->unk108, &temp_s0->unk2C);
    uvGfxBegin();
    func_8034B624(temp_s0->unk70);
    uvGfxEnd();
    if (demoButtonPress(arg0->unk9C, START_BUTTON) != 0) {
        uvEventPost(0x12, 0);
        sp54 = D_8034F850;
        temp_v0 = func_8032CF28(arg0);
        switch (temp_v0) {
        case 0:
            break;
        case 1:
            uvEventPost(0x17, 0);
            func_8032CC44(arg0);
            uvEventPost(0x18, 0);
            break;
        case 3:
            D_8037DC84 = 1;
            for (i = 0; i < 4; i++) {
                temp_s0->unk74->unk40[temp_s0->cls].unk0[i][temp_s0->veh].unk2C = D_80359A98[i];
                temp_s0->unk74->unk40[temp_s0->cls].unk0[i][temp_s0->veh].unk4 = 0;
            }
            temp_s0->test = 0;
            func_802ECE94(arg0);
            sp50 = 2;
            break;
        }
        D_8034F850 = sp54;
        uvEventPost(0x13, 0);
    }
    return sp50;
}

// ---------------------------------------------------------------------------
//  11. Phase 3b: Per-half HUD banners (Start/Shot/Points/Miss) & Cannonball HUD
// ---------------------------------------------------------------------------
RECOMP_PATCH void hudDrawLowFuel(HUDState* hud) {
    s32 y = 125;

    if ((hud->unkB40[0] != -1) && !(sHudState.unk14 < hud->unkBC8)) {
        if (hud->unkBB8 < (sHudState.unk14 - hud->unkBBC)) {
            hud->unkBCE = -1;
            hud->unkB40[0] = -1;
            return;
        }
        if (gSplitRenderPlayer >= 0) {
            y = ((gSplitRenderPlayer == 0) ? SPLIT_P1_Y0 : SPLIT_P2_Y0) + 52;
        }
        splitSetHudScissor(gSplitRenderPlayer);
        uvFontSet(6);
        uvFontScale(1.0, 1.0);
        if (hud->unkBCC != 0) {
            uvFontColor(0xFF, 0xFF, 0xFF, 0xFF);
        } else {
            uvFontColor(0xFF, 0x00, 0x00, 0xFF);
        }
        uvFontPrintStr16((SCREEN_WIDTH / 2) - ((uvFontStr16Width(&hud->unkB40[0]) - 16) / 2), y, &hud->unkB40[0], 0x28, 0xFFE);
    }
}

RECOMP_PATCH void hudDrawStartText(HUDState* hud) {
    s32 y = 140;

    // Called for every vehicle after its instruments, in each player's view.
    if (gFreePlayActive) {
        freeRocketsDrawHud((gSplitRenderPlayer >= 0) ? gSplitRenderPlayer : 0);
    }

    if ((hud->unkBD0[0] != -1) && !(sHudState.unk14 < hud->unkC58)) {
        if (hud->unkC48 < (sHudState.unk14 - hud->unkC4C)) {
            hud->unkC5E = -1;
            hud->unkBD0[0] = -1;
            return;
        }
        if (gSplitRenderPlayer >= 0) {
            y = ((gSplitRenderPlayer == 0) ? SPLIT_P1_Y0 : SPLIT_P2_Y0) + 70;
        }
        splitSetHudScissor(gSplitRenderPlayer);
        uvFontSet(6);
        uvFontScale(1.0, 1.0);
        if (hud->unkC5C != 0) {
            uvFontColor(0xFF, 0xFF, 0xFF, 0xFF);
        } else {
            uvFontColor(0x00, 0x28, 0xFF, 0xFF);
        }
        uvFontPrintStr16((SCREEN_WIDTH / 2) - ((uvFontStr16Width(&hud->unkBD0[0]) - 16) / 2), y, &hud->unkBD0[0], 0x28, 0xFFE);
    }
}

typedef struct {
    s32 unk0;
    s32 unk4;
    s32 unk8;
    s32 unkC;
    s32 unk10;
} SplitCbCompassSpan;

static const s32 sCbCompassTex[4] = { 0x132, 0x131, 0x133, 0x134 };
static const s32 sCbCompassAng[4] = { -45, 45, 135, -135 };

RECOMP_PATCH void hudDrawCannonball(HUDState* arg0) {
    s32 temp_s1_2;
    s32 spF8;
    s32 i;
    s32 var_v0;
    s32 spEC;
    s32 spE8;
    f32 var_ft5;
    f32 var_fv0;
    s32 spC4 = 0;
    f32 var_fv1;
    f32 temp;
    s32 temp_ft3;
    s32 temp_v1;
    s32 temp_s1;
    s32 temp_s1_5;
    s32 var_a2;
    u32 var_a3;
    s32 spA0;
    s32 var_s0_3;
    SplitCbCompassSpan sp60[3];
    s32 split = (gSplitRenderPlayer >= 0);
    s32 yBase = split ? ((gSplitRenderPlayer == 0) ? SPLIT_P1_Y0 : SPLIT_P2_Y0) : 0;
    s32 compDy = split ? (yBase - 19) : 0;
    s32 elevDy = split ? (yBase - 24) : 0;

    splitSetHudScissor(gSplitRenderPlayer);

    if (arg0->speed == 0.0f) {
        // Power label & gauge
        if (split) {
            uvGfxStatePush();
            uvGfxSetFlags(GFX_STATE_XLU);
            uvGfxClearFlags(GFX_STATE_AA | GFX_STATE_ZBUFFER);
            uvGfxBindTexture(0x12D);
            uvVtxBeginPoly();
            uvVtx(27, yBase + 26, 0, 0, 0, 255, 255, 255, 255);
            uvVtx(48, yBase + 26, 0, 0x2A0, 0, 255, 255, 255, 255);
            uvVtx(48, yBase + 35, 0, 0x2A0, 0x120, 255, 255, 255, 255);
            uvVtx(27, yBase + 35, 0, 0, 0x120, 255, 255, 255, 255);
            uvVtxEndPoly();
            uvGfxStatePop();

            uvGfxStatePush();
            uvGfxSetFlags(GFX_STATE_XLU);
            uvGfxClearFlags(GFX_STATE_AA | GFX_STATE_ZBUFFER);
            uvGfxBindTexture(0x12B);
            uvVtxBeginPoly();
            uvVtx(29, yBase + 37, 0, 0, 0, 255, 255, 255, 255);
            uvVtx(43, yBase + 37, 0, 0x1C0, 0, 255, 255, 255, 255);
            uvVtx(43, yBase + 73, 0, 0x1C0, 0x7E0, 255, 255, 255, 255);
            uvVtx(29, yBase + 73, 0, 0, 0x7E0, 255, 255, 255, 255);
            uvVtxEndPoly();
            uvGfxStatePop();

            uvGfxStatePush();
            uvGfxSetFlags(GFX_STATE_XLU);
            uvGfxClearFlags(GFX_STATE_AA | GFX_STATE_ZBUFFER);
            uvGfxBindTexture(0x12A);
            uvVtxBeginPoly();
            uvVtx(29, yBase + 73, 0, 0, 0, 255, 255, 255, 255);
            uvVtx(43, yBase + 73, 0, 0x1C0, 0, 255, 255, 255, 255);
            uvVtx(43, yBase + 109, 0, 0x1C0, 0x800, 255, 255, 255, 255);
            uvVtx(29, yBase + 109, 0, 0, 0x800, 255, 255, 255, 255);
            uvVtxEndPoly();
            uvGfxStatePop();

            temp_s1 = (s32)(arg0->power * 68.0f) + yBase + 39;
            uvGfxStatePush();
            uvGfxSetFlags(GFX_STATE_XLU);
            uvGfxClearFlags(GFX_STATE_AA | GFX_STATE_ZBUFFER);
            uvVtxBeginPoly();
            uvVtx(33, temp_s1, 0, 0, 0, 0, 0, 0, 255);
            uvVtx(40, temp_s1, 0, 0, 0, 0, 0, 0, 255);
            uvVtx(40, yBase + 107, 0, 0, 0, 0, 0, 0, 255);
            uvVtx(33, yBase + 107, 0, 0, 0, 0, 0, 0, 255);
            uvVtxEndPoly();
            uvGfxStatePop();

            for (i = 0; i < arg0->unk8; i++) {
                temp_s1_2 = i * 16;
                uvGfxStatePush();
                uvGfxSetFlags(GFX_STATE_XLU);
                uvGfxClearFlags(GFX_STATE_AA | GFX_STATE_ZBUFFER);
                uvGfxBindTexture(0x12C);
                uvVtxBeginPoly();
                uvVtx(temp_s1_2 + 50, yBase + 95, 0, 0, 0, 255, 255, 255, 255);
                uvVtx(temp_s1_2 + 65, yBase + 95, 0, 0x1C0, 0, 255, 255, 255, 255);
                uvVtx(temp_s1_2 + 65, yBase + 109, 0, 0x1C0, 0x1C0, 255, 255, 255, 255);
                uvVtx(temp_s1_2 + 50, yBase + 109, 0, 0, 0x1C0, 255, 255, 255, 255);
                uvVtxEndPoly();
                uvGfxStatePop();
            }
        } else {
            uvGfxStatePush();
            uvGfxSetFlags(GFX_STATE_XLU);
            uvGfxClearFlags(GFX_STATE_AA | GFX_STATE_ZBUFFER);
            uvGfxBindTexture(0x12D);
            uvVtxBeginPoly();
            uvVtx(27, 44, 0, 0, 0, 255, 255, 255, 255);
            uvVtx(48, 44, 0, 0x2A0, 0, 255, 255, 255, 255);
            uvVtx(48, 53, 0, 0x2A0, 0x120, 255, 255, 255, 255);
            uvVtx(27, 53, 0, 0, 0x120, 255, 255, 255, 255);
            uvVtxEndPoly();
            uvGfxStatePop();

            uvGfxStatePush();
            uvGfxSetFlags(GFX_STATE_XLU);
            uvGfxClearFlags(GFX_STATE_AA | GFX_STATE_ZBUFFER);
            uvGfxBindTexture(0x12B);
            uvVtxBeginPoly();
            uvVtx(29, 55, 0, 0, 0, 255, 255, 255, 255);
            uvVtx(43, 55, 0, 0x1C0, 0, 255, 255, 255, 255);
            uvVtx(43, 119, 0, 0x1C0, 0x7E0, 255, 255, 255, 255);
            uvVtx(29, 119, 0, 0, 0x7E0, 255, 255, 255, 255);
            uvVtxEndPoly();
            uvGfxStatePop();

            uvGfxStatePush();
            uvGfxSetFlags(GFX_STATE_XLU);
            uvGfxClearFlags(GFX_STATE_AA | GFX_STATE_ZBUFFER);
            uvGfxBindTexture(0x12A);
            uvVtxBeginPoly();
            uvVtx(29, 119, 0, 0, 0, 255, 255, 255, 255);
            uvVtx(43, 119, 0, 0x1C0, 0, 255, 255, 255, 255);
            uvVtx(43, 183, 0, 0x1C0, 0x800, 255, 255, 255, 255);
            uvVtx(29, 183, 0, 0, 0x800, 255, 255, 255, 255);
            uvVtxEndPoly();
            uvGfxStatePop();

            temp_s1 = (s32)(arg0->power * 123.0f) + 59;
            uvGfxStatePush();
            uvGfxSetFlags(GFX_STATE_XLU);
            uvGfxClearFlags(GFX_STATE_AA | GFX_STATE_ZBUFFER);
            uvVtxBeginPoly();
            uvVtx(33, temp_s1, 0, 0, 0, 0, 0, 0, 255);
            uvVtx(40, temp_s1, 0, 0, 0, 0, 0, 0, 255);
            uvVtx(40, 181, 0, 0, 0, 0, 0, 0, 255);
            uvVtx(33, 181, 0, 0, 0, 0, 0, 0, 255);
            uvVtxEndPoly();
            uvGfxStatePop();

            for (i = 0; i < arg0->unk8; i++) {
                temp_s1_2 = i * 16;
                uvGfxStatePush();
                uvGfxSetFlags(GFX_STATE_XLU);
                uvGfxClearFlags(GFX_STATE_AA | GFX_STATE_ZBUFFER);
                uvGfxBindTexture(0x12C);
                uvVtxBeginPoly();
                uvVtx(temp_s1_2 + 28, 206, 0, 0, 0, 255, 255, 255, 255);
                uvVtx(temp_s1_2 + 43, 206, 0, 0x1C0, 0, 255, 255, 255, 255);
                uvVtx(temp_s1_2 + 43, 220, 0, 0x1C0, 0x1C0, 255, 255, 255, 255);
                uvVtx(temp_s1_2 + 28, 220, 0, 0, 0x1C0, 255, 255, 255, 255);
                uvVtxEndPoly();
                uvGfxStatePop();
            }
        }

        // Compass bar
        uvGfxStatePush();
        uvGfxSetFlags(GFX_STATE_XLU);
        uvGfxClearFlags(GFX_STATE_AA | GFX_STATE_ZBUFFER);
        uvVtxBeginPoly();
        uvVtx(29, 25 + compDy, 0, 0, 0, 0, 0, 0, 100);
        uvVtx(284, 25 + compDy, 0, 0, 0, 0, 0, 0, 100);
        uvVtx(284, 41 + compDy, 0, 0, 0, 0, 0, 0, 100);
        uvVtx(29, 41 + compDy, 0, 0, 0, 0, 0, 0, 100);
        uvVtxEndPoly();
        uvGfxStatePop();

        var_fv0 = -arg0->unk20 * 57.29f;
        while (var_fv0 > 180.0f) {
            var_fv0 -= 360.0f;
        }
        while (var_fv0 <= -180.0f) {
            var_fv0 += 360.0f;
        }
        var_ft5 = var_fv0 - 79.375f;
        if (var_ft5 <= -180.0f) {
            var_ft5 += 360.0f;
        }
        var_fv1 = var_ft5;

        var_a2 = 0;
        spA0 = 0;
        var_a3 = 0;
        while (var_a2 < 0xFE && spA0 < 3) {
            sp60[spA0].unkC = var_a2;
            if (!var_a3) {
                temp_ft3 = (s32)(var_fv1 / 45.0f);
                if (temp_ft3 == 0) {
                    spC4 = 0;
                } else if ((temp_ft3 == 1) || (temp_ft3 == 2)) {
                    spC4 = 1;
                } else if ((temp_ft3 == -1) || (temp_ft3 == -2)) {
                    spC4 = 3;
                } else {
                    spC4 = 2;
                }
                temp_v1 = sCbCompassAng[spC4];
                if ((spC4 == 2) && (var_fv1 < 0.0f)) {
                    var_v0 = (s32)(((var_fv1 + 360.0f) - temp_v1) * 1.6f);
                } else {
                    var_v0 = (s32)((var_fv1 - temp_v1) * 1.6f);
                }
            } else {
                var_v0 = 0;
                spC4++;
                if (spC4 >= 4) {
                    spC4 = 0;
                }
            }
            var_a3 = 1;
            var_a2 -= var_v0;
            var_a2 += 0x90;
            sp60[spA0].unk4 = var_v0;
            if (var_a2 >= 0xFF) {
                sp60[spA0].unk0 = 0xFE - sp60[spA0].unkC;
                sp60[spA0].unk8 = 0xFE;
            } else {
                sp60[spA0].unk0 = 0x90;
                sp60[spA0].unk8 = var_a2;
            }
            sp60[spA0].unk10 = spC4;
            var_fv1 += (f32)var_a2 / 1.6f;
            spA0++;
        }

        for (i = 0; i < spA0; i++) {
            if ((sp60[i].unk4 < 72) && (sp60[i].unk0 > 72)) {
                temp_s1_2 = (sp60[i].unkC - sp60[i].unk4) + 100;
                spF8 = temp_s1_2 + 4;
                uvGfxStatePush();
                uvGfxSetFlags(GFX_STATE_XLU);
                uvGfxClearFlags(GFX_STATE_AA | GFX_STATE_ZBUFFER);
                uvVtxBeginPoly();
                uvVtx(temp_s1_2, 27 + compDy, 0, 0, 0, 0, 0, 255, 255);
                uvVtx(spF8, 27 + compDy, 0, 0, 0, 0, 0, 255, 255);
                uvVtx(spF8, 29 + compDy, 0, 0, 0, 0, 0, 255, 255);
                uvVtx(temp_s1_2, 29 + compDy, 0, 0, 0, 0, 0, 255, 255);
                uvVtxEndPoly();
                uvGfxStatePop();
            }
            temp_s1_2 = sp60[i].unkC + 30;
            spF8 = sp60[i].unk8 + 30;
            spEC = sp60[i].unk4 << 5;
            spE8 = sp60[i].unk0 << 5;
            uvGfxStatePush();
            uvGfxSetFlags(GFX_STATE_XLU);
            uvGfxClearFlags(GFX_STATE_AA | GFX_STATE_ZBUFFER);
            uvGfxBindTexture(0x130);
            uvVtxBeginPoly();
            uvVtx(temp_s1_2, 26 + compDy, 0, spEC, 0, 255, 255, 255, 255);
            uvVtx(spF8, 26 + compDy, 0, spE8, 0, 255, 255, 255, 255);
            uvVtx(spF8, 33 + compDy, 0, spE8, 0xE0, 255, 255, 255, 255);
            uvVtx(temp_s1_2, 33 + compDy, 0, spEC, 0xE0, 255, 255, 255, 255);
            uvVtxEndPoly();
            uvGfxStatePop();

            uvGfxStatePush();
            uvGfxSetFlags(GFX_STATE_XLU);
            uvGfxClearFlags(GFX_STATE_AA | GFX_STATE_ZBUFFER);
            uvGfxBindTexture(sCbCompassTex[sp60[i].unk10]);
            uvVtxBeginPoly();
            uvVtx(temp_s1_2, 31 + compDy, 0, spEC, 0, 255, 215, 0, 255);
            uvVtx(spF8, 31 + compDy, 0, spE8, 0, 255, 215, 0, 255);
            uvVtx(spF8, 38 + compDy, 0, spE8, 0xE0, 255, 215, 0, 255);
            uvVtx(temp_s1_2, 38 + compDy, 0, spEC, 0xE0, 255, 215, 0, 255);
            uvVtxEndPoly();
            uvGfxStatePop();
        }

        uvGfxStatePush();
        uvGfxClearFlags(GFX_STATE_XLU | GFX_STATE_AA | GFX_STATE_ZBUFFER);
        hudDrawRect(27, 23 + compDy, 258, 19, 3, 0, 0, 0, 255);
        hudDrawRect(28, 24 + compDy, 256, 17, 1, 0, 134, 73, 255);
        uvVtxBeginPoly();
        uvVtx(153, 26 + compDy, 0, 0, 0, 255, 0, 0, 255);
        uvVtx(158, 26 + compDy, 0, 0, 0, 255, 0, 0, 255);
        uvVtx(156, 29 + compDy, 0, 0, 0, 255, 0, 0, 255);
        uvVtxEndPoly();
        uvGfxStatePop();

        // Elevation gauge
        uvGfxStatePush();
        uvGfxSetFlags(GFX_STATE_XLU);
        uvGfxClearFlags(GFX_STATE_AA | GFX_STATE_ZBUFFER);
        uvVtxBeginPoly();
        uvVtx(265, 51 + elevDy, 0, 0, 0, 0, 0, 0, 100);
        uvVtx(285, 51 + elevDy, 0, 0, 0, 0, 0, 0, 100);
        uvVtx(285, 138 + elevDy, 0, 0, 0, 0, 0, 0, 100);
        uvVtx(265, 138 + elevDy, 0, 0, 0, 0, 0, 0, 100);
        uvVtxEndPoly();
        uvGfxStatePop();

        var_fv0 = arg0->unk24 * 57.29578f;
        if (var_fv0 < -30.0f) {
            var_fv0 = -30.0f;
        }
        if (var_fv0 > 60.0f) {
            var_fv0 = 60.0f;
        }
        temp = var_fv0 - 30.0f;
        var_s0_3 = (s32)((temp - -60.0f) * 1.6f) + 7;
        if (var_s0_3 < 0) {
            var_s0_3 = 0;
        }
        temp_s1_5 = var_s0_3 + 0x56;
        if (temp_s1_5 >= 0xF5) {
            var_s0_3 = 0xB5;
        }
        var_s0_3 = var_s0_3 << 5;
        temp_s1_5 = temp_s1_5 << 5;

        uvGfxStatePush();
        uvGfxSetFlags(GFX_STATE_XLU);
        uvGfxClearFlags(GFX_STATE_AA | GFX_STATE_ZBUFFER);
        uvGfxBindTexture(0x12E);
        uvVtxBeginPoly();
        uvVtx(266, 51 + elevDy, 0, 0, var_s0_3, 255, 215, 0, 255);
        uvVtx(276, 51 + elevDy, 0, 0x140, var_s0_3, 255, 215, 0, 255);
        uvVtx(276, 138 + elevDy, 0, 0x140, temp_s1_5, 255, 215, 0, 255);
        uvVtx(266, 138 + elevDy, 0, 0, temp_s1_5, 255, 215, 0, 255);
        uvVtxEndPoly();
        uvGfxStatePop();

        uvGfxStatePush();
        uvGfxSetFlags(GFX_STATE_XLU);
        uvGfxClearFlags(GFX_STATE_AA | GFX_STATE_ZBUFFER);
        uvGfxBindTexture(0x12F);
        uvVtxBeginPoly();
        uvVtx(275, 51 + elevDy, 0, 0, var_s0_3, 255, 255, 255, 255);
        uvVtx(282, 51 + elevDy, 0, 0xE0, var_s0_3, 255, 255, 255, 255);
        uvVtx(282, 138 + elevDy, 0, 0xE0, temp_s1_5, 255, 255, 255, 255);
        uvVtx(275, 138 + elevDy, 0, 0, temp_s1_5, 255, 255, 255, 255);
        uvVtxEndPoly();
        uvGfxStatePop();

        uvGfxStatePush();
        uvGfxClearFlags(GFX_STATE_XLU | GFX_STATE_AA | GFX_STATE_ZBUFFER);
        hudDrawRect(262, 48 + elevDy, 26, 93, 3, 0, 0, 0, 255);
        hudDrawRect(263, 49 + elevDy, 24, 91, 1, 0, 169, 218, 255);
        uvVtxBeginPoly();
        uvVtx(285, 93 + elevDy, 0, 0, 0, 255, 0, 0, 255);
        uvVtx(285, 98 + elevDy, 0, 0, 0, 255, 0, 0, 255);
        uvVtx(282, 96 + elevDy, 0, 0, 0, 255, 0, 0, 255);
        uvVtxEndPoly();
        uvGfxStatePop();

        if (split) {
            hudDrawRadar(186, yBase + 102, arg0->att.x, arg0->att.y, arg0->att.heading, arg0->unk20, &arg0->radar);
            splitDrawRadarOtherPlayer(186, yBase + 102, arg0->att.x, arg0->att.y, arg0->unk20);
            if (arg0->renderFlags & HUD_RENDER_RETICLE) {
                hudDrawAimReticle((s32)arg0->reticleX, yBase + (SPLIT_HALF_H / 2) - 125, arg0->unkC74);
            }
        } else {
            hudDrawRadar(215, 222, arg0->att.x, arg0->att.y, arg0->att.heading, arg0->unk20, &arg0->radar);
            if (gOnlineActive) {
                splitDrawRadarOtherPlayer(215, 222, arg0->att.x, arg0->att.y, arg0->unk20);
            }
            if (arg0->renderFlags & HUD_RENDER_RETICLE) {
                hudDrawAimReticle((s32)arg0->reticleX, (s32)arg0->reticleY, arg0->unkC74);
            }
        }
    } else {
        if (split) {
            hudDrawSpeed(27, yBase + 22, (s32)arg0->speed, 0);
            hudSeaLevel(235, yBase + 22, (s32)arg0->altSeaLevel);
        } else {
            hudSeaLevel(235, 37, (s32)arg0->altSeaLevel);
            hudDrawAltimeter(250, 129, (s32)arg0->altitude);
            hudDrawSpeed(27, 37, (s32)arg0->speed, 0);
        }
    }
}

// ---------------------------------------------------------------------------
//  11. Phase 4: Shared 2P UI helpers, Separate 2P Pilot Select & 2P Results
// ---------------------------------------------------------------------------
void splitDrawBoxFill(s32 x0, s32 y0, s32 x1, s32 y1, u8 r, u8 g, u8 b, u8 a) {
    // Guaranteed CCW front-facing quad in Y-up 320x240 screen space
    uvVtxBeginPoly();
    uvVtx((s16)x0, (s16)y0, 0, 0, 0, r, g, b, a);
    uvVtx((s16)x1, (s16)y0, 0, 0, 0, r, g, b, a);
    uvVtx((s16)x1, (s16)y1, 0, 0, 0, r, g, b, a);
    uvVtx((s16)x0, (s16)y1, 0, 0, 0, r, g, b, a);
    uvVtxEndPoly();
}

void splitDrawBoxBorder(s32 x0, s32 y0, s32 x1, s32 y1, s32 t, u8 r, u8 g, u8 b, u8 a) {
    splitDrawBoxFill(x0, y0, x1, y0 + t, r, g, b, a);
    splitDrawBoxFill(x0, y1 - t, x1, y1, r, g, b, a);
    splitDrawBoxFill(x0, y0, x0 + t, y1, r, g, b, a);
    splitDrawBoxFill(x1 - t, y0, x1, y1, r, g, b, a);
}

s32 splitEncodeBold(const char* src, s16* dst, s32 maxChars) {
    s32 n = 0;
    while (*src != '\0' && n < maxChars) {
        char c = *src++;
        if (c >= '0' && c <= '9') {
            dst[n++] = (s16)EU_BOLD_D(c);
        } else if (c >= 'A' && c <= 'Z') {
            dst[n++] = (s16)EU_BOLD_U(c);
        } else if (c >= 'a' && c <= 'z') {
            dst[n++] = (s16)EU_BOLD_L(c);
        } else if (c == '.') {
            dst[n++] = 0x0049;
        } else if (c == '\'') {
            dst[n++] = 0x004D;
        } else if (c == '!') {
            dst[n++] = 0x00BB;
        } else {
            dst[n++] = (s16)EU_SPACE;
        }
    }
    dst[n] = 0x0FFE;
    dst[n + 1] = -1;
    return n;
}

void splitPrintBoldCentered(s32 cx, s32 y, const char* ascii, u8 r, u8 g, u8 b, u8 a) {
    s16 buf[48];
    s32 w;
    splitEncodeBold(ascii, buf, 44);
    uvFontSet(6);
    uvFontScale(1.0, 1.0);
    uvFontColor(r, g, b, a);
    w = uvFontStr16Width(buf);
    uvFontPrintStr16(cx - (w / 2), y, buf, 44, 0xFFE);
}

const char* splitPilotName(u16 pilot) {
    switch (pilot) {
    case PILOT_LARK:  return "LARK";
    case PILOT_GOOSE: return "GOOSE";
    case PILOT_HAWK:  return "HAWK";
    case PILOT_KIWI:  return "KIWI";
    case PILOT_IBIS:  return "IBIS";
    case PILOT_ROBIN: return "ROBIN";
    default:          return "PILOT";
    }
}

static const char* splitVehicleName(u8 veh) {
    switch (veh) {
    case VEHICLE_HANG_GLIDER:   return "HANG GLIDER";
    case VEHICLE_ROCKET_BELT:   return "ROCKET BELT";
    case VEHICLE_GYROCOPTER:    return "GYROCOPTER";
    case VEHICLE_CANNONBALL:    return "CANNONBALL";
    case VEHICLE_SKY_DIVING:    return "SKY DIVING";
    case VEHICLE_JUMBLE_HOPPER: return "JUMBLE HOPPER";
    case VEHICLE_BIRDMAN:       return "BIRDMAN";
    default:                    return "FLIGHT TEST";
    }
}

static const char* splitStatusName(u8 status) {
    switch (status) {
    case SPLIT_STATUS_LANDED_OK:  return "LANDED OK";
    case SPLIT_STATUS_LANDED_OUT: return "OUT OF PAD";
    case SPLIT_STATUS_CRASHED:    return "CRASHED";
    case SPLIT_STATUS_WATER:      return "WATER";
    case SPLIT_STATUS_TIMEOUT:    return "TIME UP";
    default:                      return "FINISHED";
    }
}

// ---------------------------------------------------------------------------
//  11a. Separate 2P Pilot Selection (P1 -> P2 sequential in native 3D screen)
// ---------------------------------------------------------------------------
static s32 splitRunOnlineGuestWaitRoom(Unk80362690* arg0);

RECOMP_PATCH void func_802DE5B0(Camera* camera, Unk80367868* arg1) {
    s16* str16;
    f32 rF, gF, bF;
    f32 frameTime;

    uvChan_80204B34(camera->unk22C, &camera->unk108);
    uvChan_80204FC4(camera->unk22C);

    splitSetHudScissor(-1);

    frameTime = uvGfxGetFrameTime();
    D_8034EF74 += D_8034EF78 * frameTime;
    if (D_8034EF74 > 1.0f) {
        D_8034EF74 = 1.0f;
        D_8034EF78 = -D_8034EF78;
    } else if (D_8034EF74 < 0.0f) {
        D_8034EF74 = 0.0f;
        D_8034EF78 = -D_8034EF78;
    }

    if (sSplitPilotPickStep >= 0) {
        s32 onlineRole = pw64_online_mode();
        u8 br = (sSplitPilotPickStep == 0) ? 0xFF : 0x00;
        u8 bg = (sSplitPilotPickStep == 0) ? 0x38 : 0xFF;
        u8 bb = 0xFF;

        func_80314154();
        uvGfxSetFlags(GFX_STATE_XLU);
        uvGfxClearFlags(GFX_STATE_AA | GFX_STATE_ZBUFFER);
        uvGfxBindTexture(GFX_STATE_TEXTURE_NONE);
        splitDrawBoxFill(56, 207, 264, 232, 0x08, 0x0C, 0x1A, 0xD0);
        splitDrawBoxBorder(56, 207, 264, 232, 2, br, bg, bb, 0xFF);
        if (sSplitPilotPickStep == 1 && onlineRole == ONLINE_ROLE_OFFLINE) {
            splitDrawBoxFill(172, 182, 306, 203, 0x16, 0x08, 0x1C, 0xD0);
            splitDrawBoxBorder(172, 182, 306, 203, 1, 0xFF, 0x38, 0xFF, 0xFF);
        } else if (onlineRole != ONLINE_ROLE_OFFLINE) {
            splitDrawBoxFill(172, 182, 306, 203, 0x08, 0x14, 0x24, 0xD0);
            splitDrawBoxBorder(172, 182, 306, 203, 1, 0xFF, 0xD8, 0x38, 0xFF);
        }
        func_803141E4();

        if (onlineRole == ONLINE_ROLE_HOST) {
            char codeTag[24];
            char code[8];
            pw64_online_get_code(code);
            splitPrintBoldCentered(160, 209, "HOST PILOT", 0xFF, 0x55, 0xFF, 0xFF);
            uvSprintf(codeTag, "CODE %s", code);
            splitPrintBoldCentered(239, 183, codeTag, 0xFF, 0xE6, 0x50, 0xFF);
        } else if (onlineRole == ONLINE_ROLE_GUEST) {
            char codeTag[24];
            char code[8];
            pw64_online_get_code(code);
            splitPrintBoldCentered(160, 209, "GUEST PILOT", 0x00, 0xFF, 0xFF, 0xFF);
            uvSprintf(codeTag, "CODE %s", code);
            splitPrintBoldCentered(239, 183, codeTag, 0xFF, 0xE6, 0x50, 0xFF);
        } else if (sSplitPilotPickStep == 0) {
            splitPrintBoldCentered(160, 209, "PLAYER 1 SELECT", 0xFF, 0x55, 0xFF, 0xFF);
        } else {
            char p1Tag[32];
            splitPrintBoldCentered(160, 209, "PLAYER 2 SELECT", 0x00, 0xFF, 0xFF, 0xFF);
            uvSprintf(p1Tag, "P1 %s", splitPilotName(sSplitPilot[0]));
            splitPrintBoldCentered(239, 183, p1Tag, 0xFF, 0x66, 0xFF, 0xFF);
        }
    } else {
        uvFontSet(6);
        uvFontScale(1.0, 1.0);
        fileMenuColorLerp(D_8034EF74, 214.0f, 44.0f, 145.0f, 183.0f, 255.0f, 0.0f, &rF, &gF, &bF);
        uvFontColor((u8)(s32)rF, (u8)(s32)gF, (u8)(s32)bF, 0xFF);
        str16 = textGetDataByIdx(EU_TEXT_PILOT_SEL);
        if (str16 != NULL) {
            s32 w = uvFontStr16Width(str16);
            uvFontPrintStr16((s16)(160 - (w / 2)), 206, str16, 0x14, 0xFFE);
        }
    }

    // Native highlighted pilot name at bottom-right
    str16 = textGetDataByIdx(arg1->unk4[D_8034EDC0].textId);
    uvFontSet(6);
    uvFontColor(0xFF, 0xFF, 0xFF, 0xFF);
    uvFontScale(1.0, 1.0);
    if (str16 != NULL) {
        s32 w = uvFontStr16Width(str16);
        uvFontPrintStr16(((0x1A9 - w) / 2) + 8, 30, str16, 0x14, 0xFFE);
    }
    uvFontGenDlist();
}

RECOMP_PATCH s32 gameUpdateStatePilotSelect(Unk80362690* arg0) {
    Unk80362690_Unk0* sp1C;
    s32 pilot;

    sp1C = &arg0->unkC[arg0->unk9C];
    if (gCurrentMusicId != 2) {
        sndSetMusic(2);
        sndSetMusicState(MUS_STATE_PLAY_SEQ);
        func_8033FCD0(0xFF);
    }
    hudText_8031D8E0(-1, 0.0f, 0.0f);
    hudWarningText(-1, 0.0f, 0.0f);
    uvEventPost(9, 0);

    // Exact EU pilot table & text IDs (verified from eu/RecompiledFuncs/funcs_7.c)
    D_80367868.unk4[0].pilot = PILOT_LARK;
    D_80367868.unk4[0].modelId = MODEL_PILOT_LARK;
    D_80367868.unk4[0].textId = EU_TEXT_LARK;

    D_80367868.unk4[1].pilot = PILOT_KIWI;
    D_80367868.unk4[1].modelId = MODEL_PILOT_KIWI;
    D_80367868.unk4[1].textId = EU_TEXT_KIWI;

    D_80367868.unk4[2].pilot = PILOT_GOOSE;
    D_80367868.unk4[2].modelId = MODEL_PILOT_GOOSE;
    D_80367868.unk4[2].textId = EU_TEXT_GOOSE;

    D_80367868.unk4[3].pilot = PILOT_IBIS;
    D_80367868.unk4[3].modelId = MODEL_PILOT_IBIS;
    D_80367868.unk4[3].textId = EU_TEXT_IBIS;

    D_80367868.unk4[4].pilot = PILOT_HAWK;
    D_80367868.unk4[4].modelId = MODEL_PILOT_HAWK;
    D_80367868.unk4[4].textId = EU_TEXT_HAWK;

    D_80367868.unk4[5].pilot = PILOT_ROBIN;
    D_80367868.unk4[5].modelId = MODEL_PILOT_ROBIN;
    D_80367868.unk4[5].textId = EU_TEXT_ROBIN;

    D_80367868.unk0 = 6;

    {
        s32 onlineRole = pw64_online_mode();
        if (onlineRole == ONLINE_ROLE_HOST) {
            OnlineLobbyInfo loc, rem;
            sSplitPilotPickStep = 0;
            pilot = func_802DD200(sp1C->unk70, &D_80367868);
            sSplitPilotPickStep = -1;
            func_8032D51C(0);
            if (pilot == -1) {
                return GAME_STATE_VEHICLE_CLASS_SELECT;
            }
            sSplitPilot[0] = (u16)pilot;
            sSplitPilotInitialized = 1;
            sp1C->pilot = sSplitPilot[0];
            uvMemSet(&loc, 0, sizeof(loc));
            uvMemSet(&rem, 0, sizeof(rem));
            loc.phase = 1;
            loc.launchSeq = sOnlineLaunchSeq;
            loc.pilot = sSplitPilot[0];
            loc.veh = sp1C->veh;
            loc.cls = sp1C->cls;
            loc.test = sp1C->test;
            loc.collMode = (u32)pw64_split_collision_mode();
            if (pw64_online_sync_lobby(&loc, &rem) && rem.pilot < PILOT_COUNT) {
                sSplitPilot[1] = (u16)rem.pilot;
            }
            return GAME_STATE_TEST_OVERVIEW;
        } else if (onlineRole == ONLINE_ROLE_GUEST) {
            sSplitPilotPickStep = 1;
            pilot = func_802DD200(sp1C->unk70, &D_80367868);
            sSplitPilotPickStep = -1;
            func_8032D51C(0);
            if (pilot == -1) {
                pw64_online_disconnect();
                return GAME_STATE_TITLE;
            }
            sSplitPilot[1] = (u16)pilot;
            sSplitPilotInitialized = 1;
            return splitRunOnlineGuestWaitRoom(arg0);
        }
    }

    if (pw64_split_enabled()) {
        s32 step = 0;
        while (step < 2) {
            sSplitPilotPickStep = step;
            pilot = func_802DD200(sp1C->unk70, &D_80367868);
            if (pilot == -1) {
                if (step == 0) {
                    sSplitPilotPickStep = -1;
                    func_8032D51C(0);
                    return GAME_STATE_VEHICLE_CLASS_SELECT;
                }
                // Back from P2 pick -> return to P1 pick
                step = 0;
            } else {
                sSplitPilot[step] = (u16)pilot;
                step++;
            }
        }
        sSplitPilotPickStep = -1;
        sSplitPilotInitialized = 1;
        sp1C->pilot = sSplitPilot[0];
        func_8032D51C(0);
        return GAME_STATE_TEST_OVERVIEW;
    }

    // Original 1P pilot select
    sSplitPilotPickStep = -1;
    pilot = func_802DD200(sp1C->unk70, &D_80367868);
    func_8032D51C(0);
    if (pilot == -1) {
        return GAME_STATE_VEHICLE_CLASS_SELECT;
    }
    sp1C->pilot = (u16)pilot;
    return GAME_STATE_TEST_OVERVIEW;
}

// ---------------------------------------------------------------------------
//  11b. Phase 4: Authentic Per-Player 2P Score Finalization & Results Screen
// ---------------------------------------------------------------------------
static void splitFinalizeScores(Unk80362690* arg0, s32 isCannonball) {
    s32 p;
    s32 onlineRole = pw64_online_mode();

    if (isCannonball) {
        for (p = 0; p < 2; p++) {
            s32 i;
            s32 sum = 0;
            if (onlineRole != ONLINE_ROLE_OFFLINE && p != sOnlineLocalPlayer) {
                continue;
            }
            for (i = 0; i < 4; i++) {
                sum += sSplitStats[p].cannonPts[i];
            }
            sSplitStats[p].cannonTotal = (s16)sum;
            if (sum < 0) {
                sum = 0;
            }
            if (sum > 100) {
                sum = 100;
            }
            sSplitStats[p].totalScore = (s16)sum;
        }
        return;
    }

    for (p = 0; p < 2; p++) {
        Unk80362690_Unk0* slot;
        Unk80364210_Unk0_Unk0* res;
        s32 total;
        s32 penalty;

        if (onlineRole != ONLINE_ROLE_OFFLINE && p != sOnlineLocalPlayer) {
            continue;
        }
        pw64_player_switch(p);
        slot = &arg0->unkC[0];
        if (slot->unk74 == NULL) {
            continue;
        }

        // Run native PW64 landing/time/altitude/penalty evaluator on this player's own Unk80364210
        slot->unk78 = (u8)func_8032B560(slot->unk74, slot->cls, slot->test, slot->veh);
        res = &slot->unk74->unk40[slot->cls].unk0[slot->test][slot->veh];

        sSplitStats[p].impactPts = res->unk6;
        sSplitStats[p].accuracyPts = res->unk4;
        sSplitStats[p].timePts = res->unkC;
        sSplitStats[p].altPts = res->unkA;
        sSplitStats[p].skyPts = (slot->veh == VEHICLE_SKY_DIVING) ? res->unk1A : 0;

        // Crash / Water zeroes landing bonuses cleanly
        if (sSplitStats[p].status == SPLIT_STATUS_CRASHED || sSplitStats[p].status == SPLIT_STATUS_WATER) {
            sSplitStats[p].impactPts = 0;
            sSplitStats[p].accuracyPts = 0;
        }

        penalty = (slot->unk74->unk38 != 0) ? slot->unk74->unk38 : res->unk18;
        sSplitStats[p].penaltyPts = (s16)penalty;

        total = sSplitStats[p].impactPts +
                sSplitStats[p].accuracyPts +
                sSplitStats[p].timePts +
                sSplitStats[p].altPts +
                sSplitStats[p].ringPts +
                sSplitStats[p].ballPts +
                sSplitStats[p].targetPts +
                sSplitStats[p].hoverPts +
                sSplitStats[p].skyPts +
                sSplitStats[p].penaltyPts;

        if (total < 0) {
            total = 0;
        }
        if (total > 100) {
            total = 100;
        }
        sSplitStats[p].totalScore = (s16)total;
    }

    pw64_player_switch(0);
}

static void splitDrawPlayerCard(s32 x0, s32 x1, s32 player, s32 isCannonball) {
    SplitPlayerStats* st = &sSplitStats[player];
    s32 cx = (x0 + x1) / 2;
    u8 acR = (player == 0) ? 0xFF : 0x00;
    u8 acG = (player == 0) ? 0x38 : 0xFF;
    u8 acB = 0xFF;
    char line[48];
    s32 objPts;
    s32 landPts;
    s32 secTotal;
    s32 mins;
    s32 secs;

    // Card background & colored accent header
    func_80314154();
    uvGfxSetFlags(GFX_STATE_XLU);
    uvGfxClearFlags(GFX_STATE_AA | GFX_STATE_ZBUFFER);
    uvGfxBindTexture(GFX_STATE_TEXTURE_NONE);
    splitDrawBoxFill(x0, 74, x1, 200, 0x0B, 0x10, 0x20, 0xD8);
    splitDrawBoxFill(x0, 178, x1, 200, acR / 4, acG / 4, acB / 4, 0xE6);
    splitDrawBoxBorder(x0, 74, x1, 200, 2, acR, acG, acB, 0xFF);
    // Score separator line
    splitDrawBoxFill(x0 + 8, 100, x1 - 8, 102, acR, acG, acB, 0xAA);
    func_803141E4();

    // Header: HOST / GUEST in Online mode, PLAYER 1 / PLAYER 2 in Split-Screen
    if (pw64_online_mode() != ONLINE_ROLE_OFFLINE) {
        splitPrintBoldCentered(cx, 179, (player == 0) ? "HOST P1" : "GUEST P2", acR, acG, acB, 0xFF);
    } else {
        splitPrintBoldCentered(cx, 179, (player == 0) ? "PLAYER 1" : "PLAYER 2", acR, acG, acB, 0xFF);
    }

    // Pilot Name
    splitPrintBoldCentered(cx, 159, splitPilotName(st->pilot), 0xFF, 0xFF, 0xFF, 0xFF);

    // Breakdown rows (100% native Font 6 @ 1.0 scale)
    if (isCannonball) {
        uvSprintf(line, "T1 %02d  T2 %02d", st->cannonPts[0], st->cannonPts[1]);
        splitPrintBoldCentered(cx, 141, line, 0xDC, 0xE4, 0xF0, 0xFF);
        uvSprintf(line, "T3 %02d  T4 %02d", st->cannonPts[2], st->cannonPts[3]);
        splitPrintBoldCentered(cx, 124, line, 0xDC, 0xE4, 0xF0, 0xFF);
        uvSprintf(line, "Hits %d", (s32)st->targetsHit);
        splitPrintBoldCentered(cx, 107, line, 0xFF, 0xE0, 0x70, 0xFF);
    } else {
        objPts = st->ringPts + st->ballPts + st->targetPts + st->hoverPts + st->skyPts;
        landPts = st->impactPts + st->accuracyPts;
        secTotal = (s32)(st->flightTime + 0.5f);
        if (secTotal < 0) {
            secTotal = 0;
        }
        mins = secTotal / 60;
        secs = secTotal % 60;

        uvSprintf(line, "Obj %d  Land %d", objPts, landPts);
        splitPrintBoldCentered(cx, 141, line, 0xDC, 0xE8, 0xFF, 0xFF);

        uvSprintf(line, "Time %dm %02ds", mins, secs);
        splitPrintBoldCentered(cx, 124, line, 0xB8, 0xD0, 0xE8, 0xFF);

        if (st->status == SPLIT_STATUS_CRASHED || st->status == SPLIT_STATUS_WATER) {
            splitPrintBoldCentered(cx, 107, splitStatusName(st->status), 0xFF, 0x55, 0x55, 0xFF);
        } else {
            splitPrintBoldCentered(cx, 107, splitStatusName(st->status), 0x70, 0xFF, 0x90, 0xFF);
        }
    }

    // Total Score (big bold gold)
    uvSprintf(line, "%d PTS", (s32)st->totalScore);
    splitPrintBoldCentered(cx, 79, line, 0xFF, 0xE6, 0x40, 0xFF);
}

static s32 splitRun2PResultsScreen(Unk80362690* arg0, s32 isCannonball) {
    Unk80362690_Unk0* temp_s0 = &arg0->unkC[0];
    s32 menuSel = 0; // 0 = Retry, 1 = Tests, 2 = Pilots
    s32 stickLock = 0;
    f32 elapsed = 0.0f;
    s32 chosenState = 0;
    s32 onlineRole = pw64_online_mode();
    const char* menuLabels[3] = { "Retry", "Tests", "Pilots" };
    s32 menuCx[3] = { 58, 160, 262 };

    splitFinalizeScores(arg0, isCannonball);
    if (onlineRole != ONLINE_ROLE_OFFLINE) {
        splitOnlineSendLocalState(arg0, sOnlineLocalPlayer);
        pw64_player_switch(0);
    }

    hudText_8031D8E0(-1, 0.0f, 0.0f);
    hudWarningText(-1, 0.0f, 0.0f);
    hudGetState()->renderFlags = 0;
    hud_8031DAA8(0, 0.0f);

    if (gCurrentMusicId != BGM_RESULTS) {
        uvEventPost(0x12, 0);
        sndSetMusic(BGM_RESULTS);
        sndSetMusicState(MUS_STATE_PLAY_SEQ);
        func_8033FCD0(0xFF);
    }

    pw64_split_pads(0); // a menu again: P1 reads every pad
    pw64_debug(0x2B40, sSplitStats[0].totalScore, sSplitStats[1].totalScore, (s32)temp_s0->veh);

    while (chosenState == 0) {
        f32 stickX;
        f32 stickY;
        s32 btnPress;
        s32 i;

        demo_80323020();
        func_80313D74();
        elapsed += D_8034F854;

        // Online mode: keep exchanging final scores & Host menu selection
        if (onlineRole != ONLINE_ROLE_OFFLINE) {
            OnlineLobbyInfo locL, remL;
            OnlineStatePacket remSt;
            s32 remoteP = 1 - sOnlineLocalPlayer;

            splitOnlineSendLocalState(arg0, sOnlineLocalPlayer);
            if (pw64_online_recv_state(&remSt)) {
                sSplitStats[remoteP].status       = (u8)remSt.status;
                sSplitStats[remoteP].ringsCleared = (u8)remSt.ringsCleared;
                sSplitStats[remoteP].ballsPopped  = (u8)remSt.ballsPopped;
                sSplitStats[remoteP].targetsHit   = (u8)remSt.targetsHit;
                sSplitStats[remoteP].ringPts      = (s16)remSt.ringPts;
                sSplitStats[remoteP].ballPts      = (s16)remSt.ballPts;
                sSplitStats[remoteP].targetPts    = (s16)remSt.targetPts;
                sSplitStats[remoteP].hoverPts     = (s16)remSt.hoverPts;
                sSplitStats[remoteP].skyPts       = (s16)remSt.skyPts;
                sSplitStats[remoteP].impactPts    = (s16)remSt.impactPts;
                sSplitStats[remoteP].accuracyPts  = (s16)remSt.accuracyPts;
                sSplitStats[remoteP].timePts      = (s16)remSt.timePts;
                sSplitStats[remoteP].altPts       = (s16)remSt.altPts;
                sSplitStats[remoteP].penaltyPts   = (s16)remSt.penaltyPts;
                sSplitStats[remoteP].cannonPts[0] = (s16)remSt.cannonPts[0];
                sSplitStats[remoteP].cannonPts[1] = (s16)remSt.cannonPts[1];
                sSplitStats[remoteP].cannonPts[2] = (s16)remSt.cannonPts[2];
                sSplitStats[remoteP].cannonPts[3] = (s16)remSt.cannonPts[3];
                sSplitStats[remoteP].cannonTotal  = (s16)remSt.cannonTotal;
                sSplitStats[remoteP].totalScore   = (s16)remSt.totalScore;
                sSplitStats[remoteP].flightTime   = remSt.flightTime;
            }
            pw64_player_switch(0);

            uvMemSet(&locL, 0, sizeof(locL));
            uvMemSet(&remL, 0, sizeof(remL));
            locL.phase = 4;
            locL.launchSeq = (onlineRole == ONLINE_ROLE_HOST) ? sOnlineLaunchSeq : sOnlineLastLaunchSeq;
            locL.pilot = sSplitPilot[sOnlineLocalPlayer];
            locL.veh = temp_s0->veh;
            locL.cls = temp_s0->cls;
            locL.test = temp_s0->test;
            locL.collMode = (u32)sOnlineCollMode;
            if (pw64_online_sync_lobby(&locL, &remL) && onlineRole == ONLINE_ROLE_GUEST) {
                if (remL.phase == 2 && remL.launchSeq > sOnlineLastLaunchSeq) {
                    sOnlineLastLaunchSeq = remL.launchSeq;
                    temp_s0->veh = (u8)remL.veh;
                    temp_s0->cls = (u8)remL.cls;
                    temp_s0->test = (u8)remL.test;
                    sSplitPilot[0] = (u16)remL.pilot;
                    sOnlineCollMode = (s32)remL.collMode;
                    chosenState = GAME_STATE_TEST_SETUP;
                } else if (remL.menuAction == 1 && remL.launchSeq >= sOnlineLastLaunchSeq) {
                    chosenState = GAME_STATE_TEST_SETUP;
                } else if (remL.menuAction == 2 || remL.menuAction == 3) {
                    chosenState = GAME_STATE_PILOT_SELECT;
                }
            }
        }

        // Accept menu navigation (offline: either P1/P2; online: Host chooses, Guest can press B to leave)
        if (elapsed >= 0.45f && chosenState == 0) {
            if (onlineRole == ONLINE_ROLE_GUEST) {
                btnPress = (gControllerInfo[0].button & ~gControllerInfo[0].prevButton);
                if (btnPress & B_BUTTON) {
                    sndPlaySfx(SFX_UI_CANCEL);
                    pw64_online_disconnect();
                    chosenState = GAME_STATE_TITLE;
                }
            } else {
                stickX = gControllerInfo[0].stickAxes[0];
                if (onlineRole == ONLINE_ROLE_OFFLINE && stickX > -0.25f && stickX < 0.25f) {
                    stickX = gControllerInfo[1].stickAxes[0];
                }
                stickY = gControllerInfo[0].stickAxes[1];
                if (onlineRole == ONLINE_ROLE_OFFLINE && stickY > -0.25f && stickY < 0.25f) {
                    stickY = gControllerInfo[1].stickAxes[1];
                }

                if ((stickX > 0.55f || stickY < -0.55f) && !stickLock) {
                    menuSel = (menuSel + 1) % 3;
                    stickLock = 1;
                    sndPlaySfx(SFX_UI_MOVE_CHIME);
                } else if ((stickX < -0.55f || stickY > 0.55f) && !stickLock) {
                    menuSel = (menuSel + 2) % 3;
                    stickLock = 1;
                    sndPlaySfx(SFX_UI_MOVE_CHIME);
                } else if (stickX > -0.35f && stickX < 0.35f && stickY > -0.35f && stickY < 0.35f) {
                    stickLock = 0;
                }

                btnPress = (gControllerInfo[0].button & ~gControllerInfo[0].prevButton);
                if (onlineRole == ONLINE_ROLE_OFFLINE) {
                    btnPress |= (gControllerInfo[1].button & ~gControllerInfo[1].prevButton);
                }

                // A D-pad bound to the stick as well must not move twice.
                if (stickLock) {
                    btnPress &= ~(R_JPAD | L_JPAD);
                }

                if (btnPress & R_JPAD) {
                    menuSel = (menuSel + 1) % 3;
                    sndPlaySfx(SFX_UI_MOVE_CHIME);
                } else if (btnPress & L_JPAD) {
                    menuSel = (menuSel + 2) % 3;
                    sndPlaySfx(SFX_UI_MOVE_CHIME);
                } else if (btnPress & (A_BUTTON | START_BUTTON)) {
                    sndPlaySfx(SFX_UI_CONFIRM);
                    if (menuSel == 0) {
                        chosenState = GAME_STATE_TEST_SETUP;
                    } else if (menuSel == 1) {
                        chosenState = GAME_STATE_TEST_DETAILS;
                    } else {
                        chosenState = GAME_STATE_PILOT_SELECT;
                    }
                    if (onlineRole == ONLINE_ROLE_HOST) {
                        OnlineLobbyInfo locL, remL;
                        uvMemSet(&locL, 0, sizeof(locL));
                        locL.phase = 4;
                        locL.launchSeq = sOnlineLaunchSeq;
                        locL.pilot = sSplitPilot[0];
                        locL.veh = temp_s0->veh;
                        locL.cls = temp_s0->cls;
                        locL.test = temp_s0->test;
                        locL.collMode = (u32)sOnlineCollMode;
                        locL.menuAction = (u32)(menuSel + 1);
                        pw64_online_sync_lobby(&locL, &remL);
                    }
                } else if (btnPress & B_BUTTON) {
                    sndPlaySfx(SFX_UI_CANCEL);
                    chosenState = GAME_STATE_TEST_DETAILS;
                }
            }
        }

        // Render 3D backdrop + 16:9 widescreen-safe 2P Results Scoreboard
        uvGfxBegin();
        if (!isCannonball) {
            proxAnimUpdate();
            func_8034B624(temp_s0->unk70);
        } else {
            uvChan_80204FC4(temp_s0->unk70->unk22C);
        }

        splitSetHudScissor(-1);

        // Translucent dark backdrop & title banner
        func_80314154();
        uvGfxSetFlags(GFX_STATE_XLU);
        uvGfxClearFlags(GFX_STATE_AA | GFX_STATE_ZBUFFER);
        uvGfxBindTexture(GFX_STATE_TEXTURE_NONE);
        splitDrawBoxFill(0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, 0x00, 0x04, 0x0C, 0x98);
        splitDrawBoxFill(14, 204, 306, 230, 0x0C, 0x16, 0x2E, 0xDC);
        splitDrawBoxBorder(14, 204, 306, 230, 2, 0xFF, 0xD8, 0x38, 0xFF);
        func_803141E4();

        {
            char titleBuf[48];
            if (onlineRole != ONLINE_ROLE_OFFLINE) {
                char code[8];
                pw64_online_get_code(code);
                uvSprintf(titleBuf, "ONLINE %s", code);
            } else {
                uvSprintf(titleBuf, "2P %s", splitVehicleName(temp_s0->veh));
            }
            splitPrintBoldCentered(160, 207, titleBuf, 0xFF, 0xE6, 0x50, 0xFF);
        }

        // Side-by-side P1 (Magenta) vs P2 (Cyan) cards
        splitDrawPlayerCard(12, 156, 0, isCannonball);
        splitDrawPlayerCard(164, 308, 1, isCannonball);

        // Winner Banner
        {
            const char* winTxt;
            u8 wr, wg, wb;
            if (sSplitStats[0].totalScore > sSplitStats[1].totalScore) {
                winTxt = (onlineRole != ONLINE_ROLE_OFFLINE) ? "HOST WINS !" : "PLAYER 1 WINS !";
                wr = 0xFF; wg = 0x55; wb = 0xFF;
            } else if (sSplitStats[1].totalScore > sSplitStats[0].totalScore) {
                winTxt = (onlineRole != ONLINE_ROLE_OFFLINE) ? "GUEST WINS !" : "PLAYER 2 WINS !";
                wr = 0x00; wg = 0xFF; wb = 0xFF;
            } else {
                winTxt = "DRAW GAME !";
                wr = 0xFF; wg = 0xE6; wb = 0x40;
            }
            func_80314154();
            uvGfxSetFlags(GFX_STATE_XLU);
            uvGfxClearFlags(GFX_STATE_AA | GFX_STATE_ZBUFFER);
            uvGfxBindTexture(GFX_STATE_TEXTURE_NONE);
            splitDrawBoxFill(44, 44, 276, 68, 0x0E, 0x10, 0x22, 0xE4);
            splitDrawBoxBorder(44, 44, 276, 68, 2, wr, wg, wb, 0xFF);
            func_803141E4();
            splitPrintBoldCentered(160, 46, winTxt, wr, wg, wb, 0xFF);
        }

        // Bottom menu bar (Guest sees waiting notice + B to leave)
        if (onlineRole == ONLINE_ROLE_GUEST) {
            func_80314154();
            uvGfxSetFlags(GFX_STATE_XLU);
            uvGfxClearFlags(GFX_STATE_AA | GFX_STATE_ZBUFFER);
            uvGfxBindTexture(GFX_STATE_TEXTURE_NONE);
            splitDrawBoxFill(32, 14, 288, 38, 0x0E, 0x14, 0x24, 0xD4);
            splitDrawBoxBorder(32, 14, 288, 38, 1, 0x00, 0xFF, 0xFF, 0xFF);
            func_803141E4();
            splitPrintBoldCentered(160, 16, "WAITING FOR HOST", 0x00, 0xFF, 0xFF, 0xFF);
        } else {
            func_80314154();
            uvGfxSetFlags(GFX_STATE_XLU);
            uvGfxClearFlags(GFX_STATE_AA | GFX_STATE_ZBUFFER);
            uvGfxBindTexture(GFX_STATE_TEXTURE_NONE);
            for (i = 0; i < 3; i++) {
                s32 bx0 = menuCx[i] - 46;
                s32 bx1 = menuCx[i] + 46;
                if (i == menuSel) {
                    splitDrawBoxFill(bx0, 14, bx1, 38, 0x26, 0x38, 0x62, 0xEB);
                    splitDrawBoxBorder(bx0, 14, bx1, 38, 2, 0xFF, 0xE6, 0x40, 0xFF);
                } else {
                    splitDrawBoxFill(bx0, 14, bx1, 38, 0x0E, 0x14, 0x24, 0xC8);
                    splitDrawBoxBorder(bx0, 14, bx1, 38, 1, 0x68, 0x7A, 0x98, 0xFF);
                }
            }
            func_803141E4();

            for (i = 0; i < 3; i++) {
                if (i == menuSel) {
                    splitPrintBoldCentered(menuCx[i], 16, menuLabels[i], 0xFF, 0xF0, 0x60, 0xFF);
                } else {
                    splitPrintBoldCentered(menuCx[i], 16, menuLabels[i], 0xC4, 0xCE, 0xDC, 0xFF);
                }
            }
        }

        uvFontGenDlist();
        uvGfxEnd();
    }

    sSplitResultsPending = 0;
    func_802ECE94(arg0);
    if (chosenState == GAME_STATE_TEST_SETUP) {
        sndPlaySfx(SFX_UI_TEST_START);
    }
    return chosenState;
}

RECOMP_PATCH s32 gameUpdateStateResults(Unk80362690* arg0) {
    Unk80362690_Unk0* temp_s0;
    s32 var_v1;
    f32 sp38;
    f32 var_fs0;

    if (gSplitActive || sSplitResultsPending) {
        uvEventPost(0xC, 0);
        return splitRun2PResultsScreen(arg0, 0);
    }

    // ---- Original 1P gameUpdateStateResults ----
    var_fs0 = 0.0f;
    temp_s0 = &arg0->unkC[arg0->unk9C];
    uvEventPost(0xC, 0);
    if (arg0->unkA4) {
        func_802EBBC8(arg0);
        if (D_8034F164 != 0) {
            return 2;
        }
        func_80344258(1);
        return GAME_STATE_TITLE;
    }
    if (temp_s0->veh == VEHICLE_CANNONBALL) {
        D_803676FC = (CannonballData*)D_80362748[arg0->unk9C];
        cannonLandedFrame(D_803676FC);
        return GAME_STATE_TEST_UPDATE;
    }
    if (temp_s0->unk79 != 0) {
        switch (temp_s0->veh) {
        case VEHICLE_HANG_GLIDER:
            func_802F041C((HangGliderData*)temp_s0->vehicleData);
            break;
        case VEHICLE_GYROCOPTER:
            func_802F764C((GyrocopterData*)temp_s0->vehicleData);
            break;
        case VEHICLE_ROCKET_BELT:
            func_80325E1C((RocketBeltData*)temp_s0->vehicleData);
            break;
        case VEHICLE_CANNONBALL:
            cannonPilotLand((CannonballData*)temp_s0->vehicleData);
            break;
        case VEHICLE_BIRDMAN:
            bird_802CD0F8((BirdmanData*)temp_s0->vehicleData);
            break;
        }
    }
    temp_s0->unk78 = (u8)func_8032B560(temp_s0->unk74, temp_s0->cls, temp_s0->test, temp_s0->veh);
    if (temp_s0->unk7A != 0) {
        sp38 = 4.0f;
    } else if (temp_s0->unk79 != 0) {
        sp38 = 1.0f;
    } else {
        sp38 = 4.0f;
    }
    while (var_fs0 < sp38) {
        switch (temp_s0->veh) {
        case VEHICLE_HANG_GLIDER:
            func_802EEB00((HangGliderData*)temp_s0->vehicleData, temp_s0->unk78);
            break;
        case VEHICLE_GYROCOPTER:
            func_802F56B4((GyrocopterData*)temp_s0->vehicleData, temp_s0->unk78);
            break;
        case VEHICLE_ROCKET_BELT:
            func_803273C8((RocketBeltData*)temp_s0->vehicleData, temp_s0->unk78);
            break;
        case VEHICLE_CANNONBALL:
            cannonMovementFrame((CannonballData*)temp_s0->vehicleData, arg0->state);
            break;
        case VEHICLE_SKY_DIVING:
            skydivingMovementFrame((SkyDivingData*)temp_s0->vehicleData, arg0->state);
            break;
        case VEHICLE_BIRDMAN:
            bird_802CEB68((BirdmanData*)temp_s0->vehicleData, temp_s0->unk78);
            break;
        }
        uvGfxBegin();
        proxAnimUpdate();
        taskFrameUpdate(&temp_s0->unk2C, 0.0f);
        func_8034B624(temp_s0->unk70);
        func_80313D74();
        uvGfxEnd();
        var_fs0 += D_8034F854;
    }
    hudText_8031D8E0(-1, 0.0f, 0.0f);
    hudWarningText(-1, 0.0f, 0.0f);
    hudGetState()->renderFlags = 0;
    hud_8031DAA8(0, 0.0f);
    resultInit(1);
    while ((var_v1 = resultMenuChoose(1)) == 0) {
        switch (temp_s0->veh) {
        case VEHICLE_HANG_GLIDER:
            func_802EEB00((HangGliderData*)temp_s0->vehicleData, temp_s0->unk78);
            break;
        case VEHICLE_GYROCOPTER:
            func_802F56B4((GyrocopterData*)temp_s0->vehicleData, temp_s0->unk78);
            break;
        case VEHICLE_ROCKET_BELT:
            func_803273C8((RocketBeltData*)temp_s0->vehicleData, temp_s0->unk78);
            break;
        case VEHICLE_CANNONBALL:
            cannonMovementFrame((CannonballData*)temp_s0->vehicleData, arg0->state);
            break;
        case VEHICLE_SKY_DIVING:
            skydivingMovementFrame((SkyDivingData*)temp_s0->vehicleData, arg0->state);
            break;
        case VEHICLE_BIRDMAN:
            bird_802CEB68((BirdmanData*)temp_s0->vehicleData, temp_s0->unk78);
            break;
        }
        uvGfxBegin();
        proxAnimUpdate();
        taskFrameUpdate(&temp_s0->unk2C, 0.0f);
        func_8034B624(temp_s0->unk70);
        resultDrawTally(1);
        if (gCurrentMusicId != BGM_RESULTS) {
            uvEventPost(0x12, 0);
            sndSetMusic(BGM_RESULTS);
            sndSetMusicState(MUS_STATE_PLAY_SEQ);
            func_8033FCD0(0xFF);
        }
        uvGfxEnd();
    }

    resultDeinit();
    func_802ECE94(arg0);
    if (var_v1 == GAME_STATE_TEST_SETUP) {
        sndPlaySfx(SFX_UI_TEST_START);
    }
    return var_v1;
}

RECOMP_PATCH s32 gameUpdateStateResultsCB(Unk80362690* arg0) {
    s32 ret;

    if (sSplitResultsPending) {
        return splitRun2PResultsScreen(arg0, 1);
    }

    ret = resultHandler(1);
    func_802ECE94(arg0);
    if (ret == GAME_STATE_TEST_SETUP) {
        sndPlaySfx(SFX_UI_TEST_START);
    }
    return ret;
}

// ---------------------------------------------------------------------------
//  12. Phase 5: Native 6-Character Online Lobby UI & Guest Waiting Room
// ---------------------------------------------------------------------------
static const char sOnlineAlphabet[33] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";

static s32 splitOnlineAlphaIdx(char c) {
    s32 i;
    for (i = 0; i < 32; i++) {
        if (sOnlineAlphabet[i] == c) {
            return i;
        }
    }
    return 0;
}

static void splitDrawCodeTiles(const char* code6, s32 activeSlot, u8 acR, u8 acG, u8 acB) {
    s32 i;
    s32 startX = 46; // 6 tiles * 34px + 5 * 5px = 229px -> centered around x=160
    s32 tileW = 34;
    s32 gap = 5;
    s32 y0 = 114;
    s32 y1 = 152;

    func_80314154();
    uvGfxSetFlags(GFX_STATE_XLU);
    uvGfxClearFlags(GFX_STATE_AA | GFX_STATE_ZBUFFER);
    uvGfxBindTexture(GFX_STATE_TEXTURE_NONE);
    for (i = 0; i < 6; i++) {
        s32 tx0 = startX + i * (tileW + gap);
        s32 tx1 = tx0 + tileW;
        if (i == activeSlot) {
            splitDrawBoxFill(tx0, y0, tx1, y1, 0x24, 0x34, 0x5C, 0xEC);
            splitDrawBoxBorder(tx0, y0, tx1, y1, 2, 0xFF, 0xE6, 0x40, 0xFF);
        } else {
            splitDrawBoxFill(tx0, y0, tx1, y1, 0x0C, 0x12, 0x24, 0xE0);
            splitDrawBoxBorder(tx0, y0, tx1, y1, 2, acR, acG, acB, 0xFF);
        }
    }
    func_803141E4();

    for (i = 0; i < 6; i++) {
        char chStr[2];
        s32 cx = startX + i * (tileW + gap) + (tileW / 2);
        chStr[0] = (code6[i] != '\0') ? code6[i] : ' ';
        chStr[1] = '\0';
        if (i == activeSlot) {
            splitPrintBoldCentered(cx + 2, 124, chStr, 0xFF, 0xF0, 0x60, 0xFF);
        } else {
            splitPrintBoldCentered(cx + 2, 124, chStr, 0xFF, 0xFF, 0xFF, 0xFF);
        }
    }
}

s32 splitRunOnlineLobbyScreen(void) {
    Camera* camera = D_80362690->unkC[D_80362690->unk9C].unk70;
    s32 sub = 0;      // 0=Mode Select, 1=Host Lobby, 2=Join 6-Char Code Entry
    s32 modeSel = 0;  // 0=Host Game, 1=Join Game
    s32 cursor = 0;   // 0..5 active code slot in Join screen
    s32 joinSubmitted = 0;
    s32 stickLock = 0;
    f32 connectedDelay = 0.0f;
    char relayBuf[48];

    if (!sOnlineJoinInit) {
        char envCode[8];
        if (pw64_online_get_env_join(envCode)) {
            s32 k;
            for (k = 0; k < 6; k++) {
                sOnlineJoinBuf[k] = envCode[k];
            }
            sOnlineJoinBuf[6] = '\0';
        }
        sOnlineJoinInit = 1;
    }

    pw64_online_get_relay(relayBuf);
    // Clear any leftover keyboard edge states before entering
    while (pw64_online_poll_key() != 0) {}

    while (TRUE) {
        f32 sx, sy;
        s32 btnPress;
        u32 stPack = pw64_online_status();
        u32 netState = stPack & 0xFu;
        u32 pingMs = (stPack >> 8) & 0xFFFFu;
        u32 peerOk = (stPack >> 24) & 1u;

        demo_80323020();
        func_80313D74();
        if (D_80378CE0 != NULL) {
            func_80343B5C();
            D_80378CE0->unk22C += D_8034F854;
        }

        sx = gControllerInfo[0].stickAxes[0];
        sy = gControllerInfo[0].stickAxes[1];
        btnPress = (gControllerInfo[0].button & ~gControllerInfo[0].prevButton);
        if (sx > -0.35f && sx < 0.35f && sy > -0.35f && sy < 0.35f) {
            stickLock = 0;
        }

        if (sub == 0) {
            // Mode Select: HOST GAME vs JOIN GAME
            if (((sy < -0.55f || sy > 0.55f || sx < -0.55f || sx > 0.55f) && !stickLock) ||
                (btnPress & (U_JPAD | D_JPAD | L_JPAD | R_JPAD))) {
                modeSel ^= 1;
                stickLock = 1;
                sndPlaySfx(SFX_UI_MOVE_CHIME);
            } else if (btnPress & (A_BUTTON | START_BUTTON)) {
                sndPlaySfx(SFX_UI_CONFIRM);
                if (modeSel == 0) {
                    sub = 1;
                    connectedDelay = 0.0f;
                    pw64_online_host_start();
                } else {
                    sub = 2;
                    joinSubmitted = 0;
                    connectedDelay = 0.0f;
                    while (pw64_online_poll_key() != 0) {}
                }
            } else if (btnPress & B_BUTTON) {
                sndPlaySfx(SFX_UI_CANCEL);
                pw64_online_disconnect();
                return ONLINE_ROLE_OFFLINE;
            }
        } else if (sub == 1) {
            // Host 6-Char Room Code Lobby
            if (netState == ONLINE_STATE_CONNECTED && peerOk) {
                connectedDelay += D_8034F854;
                if (connectedDelay >= 0.9f || (btnPress & (A_BUTTON | START_BUTTON))) {
                    sndPlaySfx(SFX_UI_CONFIRM);
                    return ONLINE_ROLE_HOST;
                }
            } else if (btnPress & B_BUTTON) {
                sndPlaySfx(SFX_UI_CANCEL);
                pw64_online_disconnect();
                sub = 0;
            }
        } else if (sub == 2) {
            // Join 6-Char Code Entry
            if (joinSubmitted && netState == ONLINE_STATE_CONNECTED && peerOk) {
                connectedDelay += D_8034F854;
                if (connectedDelay >= 0.7f || (btnPress & (A_BUTTON | START_BUTTON))) {
                    sndPlaySfx(SFX_UI_CONFIRM);
                    return ONLINE_ROLE_GUEST;
                }
            } else {
                u32 kch = pw64_online_poll_key();
                if (joinSubmitted && netState == ONLINE_STATE_ERROR) {
                    // Allow editing code again after error
                    joinSubmitted = 0;
                }
                if (kch != 0 && !joinSubmitted) {
                    if (kch == '\b') {
                        if (cursor > 0) {
                            cursor--;
                        }
                        sndPlaySfx(SFX_UI_MOVE_CHIME);
                    } else if (kch == '\r') {
                        sndPlaySfx(SFX_UI_CONFIRM);
                        joinSubmitted = 1;
                        pw64_online_join_start(sOnlineJoinBuf);
                    } else {
                        sOnlineJoinBuf[cursor] = (char)kch;
                        if (cursor < 5) {
                            cursor++;
                        }
                        sndPlaySfx(SFX_UI_MOVE_CHIME);
                    }
                }
                if (!joinSubmitted) {
                    if ((sx > 0.55f && !stickLock) || (btnPress & R_JPAD)) {
                        cursor = (cursor + 1) % 6;
                        stickLock = 1;
                        sndPlaySfx(SFX_UI_MOVE_CHIME);
                    } else if ((sx < -0.55f && !stickLock) || (btnPress & L_JPAD)) {
                        cursor = (cursor + 5) % 6;
                        stickLock = 1;
                        sndPlaySfx(SFX_UI_MOVE_CHIME);
                    } else if ((sy > 0.55f && !stickLock) || (btnPress & U_JPAD)) {
                        s32 idx = splitOnlineAlphaIdx(sOnlineJoinBuf[cursor]);
                        sOnlineJoinBuf[cursor] = sOnlineAlphabet[(idx + 1) % 32];
                        stickLock = 1;
                        sndPlaySfx(SFX_UI_MOVE_CHIME);
                    } else if ((sy < -0.55f && !stickLock) || (btnPress & D_JPAD)) {
                        s32 idx = splitOnlineAlphaIdx(sOnlineJoinBuf[cursor]);
                        sOnlineJoinBuf[cursor] = sOnlineAlphabet[(idx + 31) % 32];
                        stickLock = 1;
                        sndPlaySfx(SFX_UI_MOVE_CHIME);
                    } else if (btnPress & (A_BUTTON | START_BUTTON)) {
                        sndPlaySfx(SFX_UI_CONFIRM);
                        joinSubmitted = 1;
                        pw64_online_join_start(sOnlineJoinBuf);
                    }
                }
                if (btnPress & B_BUTTON) {
                    sndPlaySfx(SFX_UI_CANCEL);
                    pw64_online_disconnect();
                    joinSubmitted = 0;
                    sub = 0;
                }
            }
        }

        // Render 3D Crescent Island Title backdrop + crisp Online Lobby overlay
        uvGfxBegin();
        uvChan_80204FC4(camera->unk22C);
        splitSetHudScissor(-1);

        func_80314154();
        uvGfxSetFlags(GFX_STATE_XLU);
        uvGfxClearFlags(GFX_STATE_AA | GFX_STATE_ZBUFFER);
        uvGfxBindTexture(GFX_STATE_TEXTURE_NONE);
        splitDrawBoxFill(0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, 0x00, 0x06, 0x12, 0x9C);
        // Header box
        splitDrawBoxFill(18, 198, 302, 226, 0x0C, 0x16, 0x2E, 0xE2);
        splitDrawBoxBorder(18, 198, 302, 226, 2, 0x00, 0xFF, 0xFF, 0xFF);
        // Main panel
        splitDrawBoxFill(18, 46, 302, 192, 0x0A, 0x10, 0x20, 0xDC);
        splitDrawBoxBorder(18, 46, 302, 192, 2, 0x48, 0x70, 0xA8, 0xFF);
        // Relay footer strip
        splitDrawBoxFill(18, 16, 302, 40, 0x08, 0x0C, 0x18, 0xD8);
        splitDrawBoxBorder(18, 16, 302, 40, 1, 0x58, 0x6A, 0x88, 0xFF);
        func_803141E4();

        splitPrintBoldCentered(160, 202, "ONLINE MULTIPLAYER", 0x00, 0xFF, 0xFF, 0xFF);

        if (sub == 0) {
            func_80314154();
            uvGfxSetFlags(GFX_STATE_XLU);
            uvGfxClearFlags(GFX_STATE_AA | GFX_STATE_ZBUFFER);
            uvGfxBindTexture(GFX_STATE_TEXTURE_NONE);
            // Host Game button
            if (modeSel == 0) {
                splitDrawBoxFill(44, 128, 276, 168, 0x38, 0x12, 0x42, 0xEB);
                splitDrawBoxBorder(44, 128, 276, 168, 2, 0xFF, 0x55, 0xFF, 0xFF);
            } else {
                splitDrawBoxFill(44, 128, 276, 168, 0x12, 0x18, 0x2A, 0xCC);
                splitDrawBoxBorder(44, 128, 276, 168, 1, 0x78, 0x88, 0xA0, 0xFF);
            }
            // Join Game button
            if (modeSel == 1) {
                splitDrawBoxFill(44, 72, 276, 112, 0x0E, 0x32, 0x44, 0xEB);
                splitDrawBoxBorder(44, 72, 276, 112, 2, 0x00, 0xFF, 0xFF, 0xFF);
            } else {
                splitDrawBoxFill(44, 72, 276, 112, 0x12, 0x18, 0x2A, 0xCC);
                splitDrawBoxBorder(44, 72, 276, 112, 1, 0x78, 0x88, 0xA0, 0xFF);
            }
            func_803141E4();

            splitPrintBoldCentered(160, 140, "HOST GAME",
                (modeSel == 0) ? 0xFF : 0xC8, (modeSel == 0) ? 0x66 : 0xD0, (modeSel == 0) ? 0xFF : 0xE0, 0xFF);
            splitPrintBoldCentered(160, 84, "JOIN GAME",
                (modeSel == 1) ? 0x00 : 0xC8, (modeSel == 1) ? 0xFF : 0xD0, (modeSel == 1) ? 0xFF : 0xE0, 0xFF);
            splitPrintBoldCentered(160, 52, "A Select   B Back", 0xA8, 0xB8, 0xD0, 0xFF);
        } else if (sub == 1) {
            char code[8];
            char err[32];
            char info[48];
            pw64_online_get_code(code);
            pw64_online_get_error(err);

            splitPrintBoldCentered(160, 164, "LOBBY CODE", 0xFF, 0x66, 0xFF, 0xFF);
            if (code[0] != '\0') {
                splitDrawCodeTiles(code, -1, 0xFF, 0x55, 0xFF);
            } else {
                splitDrawCodeTiles("      ", -1, 0x80, 0x88, 0x98);
            }

            if (netState == ONLINE_STATE_CONNECTED && peerOk) {
                uvSprintf(info, "PLAYER 2 JOINED ! %dms", (s32)pingMs);
                splitPrintBoldCentered(160, 82, info, 0x70, 0xFF, 0x90, 0xFF);
                splitPrintBoldCentered(160, 56, "Starting...", 0xFF, 0xE6, 0x50, 0xFF);
            } else if (netState == ONLINE_STATE_ERROR) {
                splitPrintBoldCentered(160, 82, (err[0] != '\0') ? err : "RELAY ERROR", 0xFF, 0x55, 0x55, 0xFF);
                splitPrintBoldCentered(160, 56, "B Back", 0xC0, 0xCA, 0xD8, 0xFF);
            } else if (netState == ONLINE_STATE_WAITING) {
                splitPrintBoldCentered(160, 82, "WAITING FOR PLAYER 2", 0x00, 0xFF, 0xFF, 0xFF);
                splitPrintBoldCentered(160, 56, "Share 6 char code", 0xB8, 0xC8, 0xDC, 0xFF);
            } else {
                splitPrintBoldCentered(160, 82, "CONNECTING...", 0xFF, 0xE6, 0x50, 0xFF);
                splitPrintBoldCentered(160, 56, "B Cancel", 0xB8, 0xC8, 0xDC, 0xFF);
            }
        } else if (sub == 2) {
            char err[32];
            char info[48];
            pw64_online_get_error(err);

            splitPrintBoldCentered(160, 164, "ENTER 6 CHAR CODE", 0x00, 0xFF, 0xFF, 0xFF);
            splitDrawCodeTiles(sOnlineJoinBuf, joinSubmitted ? -1 : cursor, 0x00, 0xFF, 0xFF);

            if (joinSubmitted && netState == ONLINE_STATE_CONNECTED && peerOk) {
                uvSprintf(info, "CONNECTED ! %dms", (s32)pingMs);
                splitPrintBoldCentered(160, 82, info, 0x70, 0xFF, 0x90, 0xFF);
                splitPrintBoldCentered(160, 56, "Entering Lobby...", 0xFF, 0xE6, 0x50, 0xFF);
            } else if (netState == ONLINE_STATE_ERROR) {
                splitPrintBoldCentered(160, 82, (err[0] != '\0') ? err : "ROOM NOT FOUND", 0xFF, 0x55, 0x55, 0xFF);
                splitPrintBoldCentered(160, 56, "A Retry   B Back", 0xB8, 0xC8, 0xDC, 0xFF);
            } else if (joinSubmitted) {
                splitPrintBoldCentered(160, 82, "JOINING ROOM...", 0xFF, 0xE6, 0x50, 0xFF);
                splitPrintBoldCentered(160, 56, "B Cancel", 0xB8, 0xC8, 0xDC, 0xFF);
            } else {
                splitPrintBoldCentered(160, 82, "Stick or Keys", 0xC8, 0xD8, 0xEC, 0xFF);
                splitPrintBoldCentered(160, 56, "A Join   B Back", 0xFF, 0xE6, 0x50, 0xFF);
            }
        }

        // Relay server address footer
        {
            char foot[56];
            uvSprintf(foot, "Relay %s", relayBuf);
            splitPrintBoldCentered(160, 19, foot, 0x98, 0xB0, 0xCC, 0xFF);
        }

        uvFontGenDlist();
        uvGfxEnd();
    }
}

static s32 splitRunOnlineGuestWaitRoom(Unk80362690* arg0) {
    Unk80362690_Unk0* sp1C = &arg0->unkC[0];
    OnlineLobbyInfo loc, rem;
    s32 hasRem = 0;

    uvMemSet(&loc, 0, sizeof(loc));
    uvMemSet(&rem, 0, sizeof(rem));
    loc.phase = 1;
    loc.launchSeq = sOnlineLastLaunchSeq;
    loc.pilot = sSplitPilot[1];

    while (TRUE) {
        s32 btnPress;
        u32 stPack = pw64_online_status();
        u32 netState = stPack & 0xFu;
        u32 pingMs = (stPack >> 8) & 0xFFFFu;
        char code[8];
        char line[48];

        demo_80323020();
        func_80313D74();
        btnPress = (gControllerInfo[0].button & ~gControllerInfo[0].prevButton);

        if (pw64_online_sync_lobby(&loc, &rem)) {
            hasRem = 1;
            if (rem.pilot < PILOT_COUNT) {
                sSplitPilot[0] = (u16)rem.pilot;
            }
            if ((rem.phase == 2 || rem.phase == 3) && rem.launchSeq > sOnlineLastLaunchSeq) {
                sOnlineLastLaunchSeq = rem.launchSeq;
                sp1C->veh = (u8)rem.veh;
                sp1C->cls = (u8)rem.cls;
                sp1C->test = (u8)rem.test;
                sp1C->pilot = sSplitPilot[0];
                sOnlineCollMode = (s32)rem.collMode;
                sndPlaySfx(SFX_UI_TEST_START);
                return GAME_STATE_TEST_SETUP;
            }
        }

        if ((btnPress & B_BUTTON) || netState == ONLINE_STATE_ERROR) {
            sndPlaySfx(SFX_UI_CANCEL);
            pw64_online_disconnect();
            return GAME_STATE_TITLE;
        }

        pw64_online_get_code(code);

        uvGfxBegin();
        uvGfxClearScreen(0x06, 0x0C, 0x1C, 0xFF);
        splitSetHudScissor(-1);

        func_80314154();
        uvGfxSetFlags(GFX_STATE_XLU);
        uvGfxClearFlags(GFX_STATE_AA | GFX_STATE_ZBUFFER);
        uvGfxBindTexture(GFX_STATE_TEXTURE_NONE);
        splitDrawBoxFill(18, 198, 302, 226, 0x0C, 0x16, 0x2E, 0xE2);
        splitDrawBoxBorder(18, 198, 302, 226, 2, 0x00, 0xFF, 0xFF, 0xFF);
        splitDrawBoxFill(18, 44, 302, 190, 0x0A, 0x10, 0x20, 0xDC);
        splitDrawBoxBorder(18, 44, 302, 190, 2, 0x48, 0x70, 0xA8, 0xFF);
        func_803141E4();

        uvSprintf(line, "ONLINE %s   %dms", code, (s32)pingMs);
        splitPrintBoldCentered(160, 202, line, 0x00, 0xFF, 0xFF, 0xFF);

        uvSprintf(line, "HOST  %s", hasRem ? splitPilotName(sSplitPilot[0]) : "PICKING");
        splitPrintBoldCentered(160, 152, line, 0xFF, 0x66, 0xFF, 0xFF);

        uvSprintf(line, "YOU   %s", splitPilotName(sSplitPilot[1]));
        splitPrintBoldCentered(160, 126, line, 0x00, 0xFF, 0xFF, 0xFF);

        splitPrintBoldCentered(160, 86, "WAITING FOR HOST", 0xFF, 0xE6, 0x50, 0xFF);
        splitPrintBoldCentered(160, 56, "B Disconnect", 0xA8, 0xB8, 0xD0, 0xFF);

        uvFontGenDlist();
        uvGfxEnd();
    }
}
