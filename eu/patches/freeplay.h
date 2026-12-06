#ifndef PW64_EU_PATCH_FREEPLAY_H
#define PW64_EU_PATCH_FREEPLAY_H

#include "patches.h"

#include "app/game.h"

/*
 * Free play: explore an island without a task. A flight test of that island and
 * vehicle is loaded for its start pad, weather and landing pads, with every
 * target list emptied. No time limit, fuel stays full, nothing is scored or
 * saved. freeplay.c holds the mode, splitscreen.c calls into it from the title
 * menu, the test setup, the flight loop and the teardown.
 */

/* 1 from the start of a free flight until the title screen is loaded again. */
extern s32 gFreePlayActive;

/* Title screen was (re)loaded. Returns 1 if the player comes from free play. */
s32 freeplayOnTitleLoad(void);

/* Returns 1 once if the pause menu asked for the selection screen. */
s32 freeplayTakeReopen(void);

/* Selection on the title screen: island, number of players (1, 2 or online),
 * then vehicle and pilot per player. Returns 1 after the flight has been set up (next state:
 * GAME_STATE_TEST_SETUP), 0 on "back". */
s32 freeplayRunSelectScreen(void);

/* Number of players of the running flight (1 or 2), their pilots and vehicles. */
s32 freeplayPlayers(void);
u16 freeplayPilot(s32 player);
u8 freeplayVehicle(s32 player);

/* Hooks of gameUpdateStateTestSetup: after taskInitTest and after taskLoad. */
void freeplayInitTask(Unk80362690* arg0, Unk80362690_Unk0* slot);
void freeplayAfterTaskLoad(Unk80362690* arg0);

/* Two players, setup: before a player's vehicle is loaded (vehicle, pilot and
 * start pad), whether the second one has to be moved aside, and when both are
 * ready to fly. */
void freeplayPlayerSetup(Unk80362690_Unk0* slot, s32 player);
s32 freeplayStartsClose(void);
/* Once per frame: the photo counter starts at zero again. */
void freeplayRefillFilm(void);
void freeplaySplitReady(Unk80362690* arg0);

/* Online: each machine flies one vehicle, player 0 is the host's and player 1
 * the guest's. freeplayLocalPlayer is 0 without a connection. */
#define FREE_PEER_OK     0
#define FREE_PEER_CHANGE 1 /* the other player went back to the selection */
#define FREE_PEER_LOST   2 /* connection gone */
s32 freeplayOnline(void);
/* How the players of a local free flight touch each other (SPLIT_COLLISION_*). */
s32 freeplayCollisionMode(void);
/* The other machine wants a rematch of this flight. */
void freeplayRematchEvent(u32 flight);
s32 freeplayLocalPlayer(void);
u32 freeplayFlightId(void);
void freeplaySetRemoteFlying(s32 flying);
/* Every frame of an online flight: keeps the room alive, returns FREE_PEER_*. */
s32 freeplayCheckPeer(void);
/* Ends the flight after FREE_PEER_CHANGE or _LOST. Returns the next state. */
s32 freeplayPeerGone(Unk80362690* arg0, s32 reason);

/* Online parts that live in splitscreen.c. */
s32 splitRunOnlineLobbyScreen(void);
void splitSetOnlineCollisionMode(s32 mode);
s32 splitFreeOnlinePauseTick(Unk80362690* arg0);

/* One frame of GAME_STATE_TEST_UPDATE with a single player. Returns the next
 * state. */
s32 freeplayUpdate(Unk80362690* arg0);

/* Parts of the frame loop. freeplayPlayerFrame moves one player (whose context
 * is active) and returns 1 when this player has to start again. */
s32 freeplayPlayerFrame(Unk80362690* arg0, Unk80362690_Unk0* slot, s32 player);
void freeplayPlayerRestart(Unk80362690* arg0, s32 player);
s32 freeplayFlying(s32 player);
s32 freeplayWantsPause(Unk80362690* arg0);
s32 freeplayPause(Unk80362690* arg0);
/* A duel was won by player 1 or 2 (winner 1 or 2): the menu that follows. */
s32 freeplayDuelOver(Unk80362690* arg0, s32 winner);

/* For the rockets: whether a player is still flying (not landed, down or on the
 * way back to the start), and a hit, after which the player starts again. */
s32 freeplayInFlight(s32 player);
void freeplayShotDown(s32 player);

/* Drawing and text helpers that live in splitscreen.c. */
#define UI_LANG_EN 0
#define UI_LANG_DE 1
#define UI_LANG_FR 2
s32 splitUiLanguage(void);
void splitDrawBoxFill(s32 x0, s32 y0, s32 x1, s32 y1, u8 r, u8 g, u8 b, u8 a);
void splitDrawBoxBorder(s32 x0, s32 y0, s32 x1, s32 y1, s32 t, u8 r, u8 g, u8 b, u8 a);
s32 splitEncodeBold(const char* src, s16* dst, s32 maxChars);
void splitPrintBoldCentered(s32 cx, s32 y, const char* ascii, u8 r, u8 g, u8 b, u8 a);
const char* splitPilotName(u16 pilot);

#endif /* PW64_EU_PATCH_FREEPLAY_H */
