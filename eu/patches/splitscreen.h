#ifndef PW64_EU_PATCH_SPLITSCREEN_H
#define PW64_EU_PATCH_SPLITSCREEN_H

#include "patches.h"

/* Host functions implemented in eu/src/splitscreen_host.cpp (eu/recomp/eu_syms.ld). */
s32 pw64_split_enabled(void);
void pw64_player_switch(s32 player_idx);
void pw64_players_sync(void);
s32 pw64_active_player(void);
void pw64_set_split_enabled(s32 enabled);
s32 pw64_split_collision_mode(void);
void pw64_split_pads(s32 separate);
void pw64_player_keep(s32 player_idx);
void pw64_player_reset(s32 player_idx);

/* Phase 5: Internet Online Multiplayer host bridges (eu/src/online_host.cpp). */
#define ONLINE_ROLE_OFFLINE 0
#define ONLINE_ROLE_HOST    1
#define ONLINE_ROLE_GUEST   2

#define ONLINE_STATE_IDLE        0
#define ONLINE_STATE_CONNECTING  1
#define ONLINE_STATE_WAITING     2
#define ONLINE_STATE_CONNECTED   3
#define ONLINE_STATE_ERROR       4

#define ONLINE_EVENT_COLLISION   1
#define ONLINE_EVENT_RING_CLEAR  2
#define ONLINE_EVENT_BALL_POP    3
#define ONLINE_EVENT_TARGET_HIT  4
#define ONLINE_EVENT_FREE_SELECT 5 /* a = number of the free flight that is left */
#define ONLINE_EVENT_FREE_REMATCH 7 /* a = number of the free flight the sender wants again */
#define ONLINE_EVENT_FREE_HIT    6 /* a = number of the free flight, b = count of the sender's hits */

typedef struct {
    u32 phase;      /* 0=lobby, 1=pilot_ready, 2=launching, 3=in_flight, 4=results; 16..18 free play */
    u32 launchSeq;  /* incremented by Host each test start / retry */
    u32 pilot;      /* 0..5 */
    u32 veh;        /* 0..6 */
    u32 cls;        /* 0..3 */
    u32 test;       /* 0..3 */
    u32 collMode;   /* 0=off, 1=bounce, 2=crash */
    u32 menuAction; /* 0=none, 1=retry, 2=tests, 3=pilots */
} OnlineLobbyInfo;

typedef struct {
    u32 seq;
    f32 simTime;
    u32 veh;
    u32 flags;      /* bit0=finished, bit1=crashed, bit2=water, bit3=validPose
                     * free play: bit0=not flying, bits 8..31 = number of the flight */
    f32 pose[16];
    f32 vel[3];
    u32 status;
    u32 ringsCleared;
    u32 ballsPopped;
    u32 targetsHit;
    s32 ringPts;
    s32 ballPts;
    s32 targetPts;
    s32 hoverPts;
    s32 skyPts;
    s32 impactPts;
    s32 accuracyPts;
    s32 timePts;
    s32 altPts;
    s32 penaltyPts;
    s32 cannonPts[4];
    s32 cannonTotal;
    s32 totalScore;
    f32 flightTime;
} OnlineStatePacket;

s32 pw64_online_mode(void);
u32 pw64_online_status(void);
void pw64_online_host_start(void);
void pw64_online_join_start(const char* code6);
void pw64_online_disconnect(void);
void pw64_online_get_code(char* out7);
void pw64_online_get_error(char* out32);
void pw64_online_get_relay(char* out48);
s32 pw64_online_get_env_join(char* out7);
s32 pw64_online_sync_lobby(const OnlineLobbyInfo* localInfo, OnlineLobbyInfo* remoteInfo);
void pw64_online_send_state(const OnlineStatePacket* pkt);
s32 pw64_online_recv_state(OnlineStatePacket* outPkt);
void pw64_online_send_event(u32 type, u32 a, u32 b);
s32 pw64_online_poll_event(u32* out3);
u32 pw64_online_poll_key(void);

extern s32 gOnlineActive;

#define SPLIT_COLLISION_OFF    0
#define SPLIT_COLLISION_BOUNCE 1
#define SPLIT_COLLISION_CRASH  2

/* Draws the other player's colored marker on the active player's radar. */
void splitDrawRadarOtherPlayer(s32 x, s32 y, f32 xOff, f32 yOff, f32 pitch);

/* Top/Bottom split-screen viewports (N64 y-up coordinates, 1-px seam at y=120). */
#define SPLIT_P1_Y0 121
#define SPLIT_P1_Y1 240
#define SPLIT_P2_Y0 0
#define SPLIT_P2_Y1 119
#define SPLIT_HALF_H 119

/* 1 while actively inside a 2P split-screen Hang Glider test, 0 otherwise. */
extern s32 gSplitActive;

/* 0 while rendering P1 (top), 1 while rendering P2 (bottom), -1 outside split draw. */
extern s32 gSplitRenderPlayer;

/* Restores a widescreen scissor restricted to the active split-screen half (3D channels). */
static inline void splitSetBandScissor(s32 player) {
    if (player == 0) {
        /* Top half: N64 y=121..240 -> screen y-down 0..119 */
        gEXSetScissor(gGfxDisplayListHead++, G_SC_NON_INTERLACE, G_EX_ORIGIN_LEFT, G_EX_ORIGIN_RIGHT,
                      0, 0, 0, SCREEN_HEIGHT - SPLIT_P1_Y0);
    } else if (player == 1) {
        /* Bottom half: N64 y=0..119 -> screen y-down 121..240 */
        gEXSetScissor(gGfxDisplayListHead++, G_SC_NON_INTERLACE, G_EX_ORIGIN_LEFT, G_EX_ORIGIN_RIGHT,
                      0, SCREEN_HEIGHT - SPLIT_P2_Y1, 0, SCREEN_HEIGHT);
    }
}

/*
 * Widescreen HUD scissor safe for gSPTextureRectangle (uvSprtDraw / uvFontGenDlist).
 * RT64's convertFixedRect subtracts horizontalMisalignment (< resScale.y) from a
 * G_EX_ORIGIN_LEFT scissor without clamping to 0 for Rectangle projections, yielding a
 * negative VkRect2D.offset.x on Vulkan (e.g. 1280x720 Expand + Clamp16x9) that drops all
 * HUD sprites and digits. Starting 1 N64 px from the left edge guarantees left >= 1 at
 * every resolution and aspect ratio while keeping all HUD elements unclipped.
 */
static inline void splitSetHudScissor(s32 player) {
    if (player == 0) {
        gEXSetScissor(gGfxDisplayListHead++, G_SC_NON_INTERLACE, G_EX_ORIGIN_LEFT, G_EX_ORIGIN_RIGHT,
                      1, 0, 0, SCREEN_HEIGHT - SPLIT_P1_Y0);
    } else if (player == 1) {
        gEXSetScissor(gGfxDisplayListHead++, G_SC_NON_INTERLACE, G_EX_ORIGIN_LEFT, G_EX_ORIGIN_RIGHT,
                      1, SCREEN_HEIGHT - SPLIT_P2_Y1, 0, SCREEN_HEIGHT);
    } else {
        gEXSetScissor(gGfxDisplayListHead++, G_SC_NON_INTERLACE, G_EX_ORIGIN_LEFT, G_EX_ORIGIN_RIGHT,
                      1, 0, 0, SCREEN_HEIGHT);
    }
}

#endif /* PW64_EU_PATCH_SPLITSCREEN_H */
