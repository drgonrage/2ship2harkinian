#ifndef MM_ONLINE_WORLD_SYNC_H
#define MM_ONLINE_WORLD_SYNC_H

#include "z64.h"

// The shared world: switches, unlocked doors, chests, torches and items. The
// server stores it for each online room, so a player who joins later or stands
// in another scene gets it too.

#ifdef __cplusplus
extern "C" {
#endif

// MARK: - Called by the game

// True while this machine shares its world with others.
s32 MMOnline_SharesWorld(void);
// The file select reads its slots after this: the room's slots while online.
void MMOnline_ChooseSaveSlots(void);
// Call these before the flag of the item is set. The others get the item too.
void MMOnline_OnChestOpened(Actor* chest, s32 getItemId, s32 chestFlag, s32 collectibleFlag, s32 slow);
void MMOnline_OnPickup(Actor* actor, s32 getItemId, s32 collectibleFlag);
void MMOnline_OnSkullToken(s32 chestFlag);
typedef enum { FAIRY_FLAG_SWITCH, FAIRY_FLAG_CHEST, FAIRY_FLAG_COLLECTIBLE } FairyFlagKind;
void MMOnline_OnStrayFairy(s32 flagKind, s32 flag);
// An egg went into the tank of the Marine Research Lab: `count` are in it now.
void MMOnline_OnZoraEggAdded(s32 count);
// Call it before the switch flag of a door is set that takes a small key.
void MMOnline_OnKeyUsed(void);
// `frames` is -1 for a torch that does not go out.
void MMOnline_OnTorchLit(Actor* torch, s32 frames);
// Another player keeps this switch down.
s32 MMOnline_IsSwitchHeld(Actor* actor, s32 switchFlag, s32 isPressedWhenSet, s32 isHeavy);
// The player opens this door. `animIndex` is the one of a door with a knob, else 0.
void MMOnline_NotifyDoorOpened(Player* player, Actor* door, s32 animIndex);

// MARK: - Called by the sync

void ObjSyokudai_LightRemote(Actor* thisx, PlayState* play, s32 frames);
// Shows the eggs of the lab's tank up to the count in the save (z_en_zoraegg.c).
void EnZoraegg_MMOnlineShowTankEggs(PlayState* play);
// Starts the get item scene. False when the player cannot do it now.
s32 Player_StartSharedGetItem(PlayState* play, Player* player, s32 getItemId, s32 fromChest);
s32 Player_IsRaisingItem(Player* player);
// Another player goes through this door. Only the door moves: the room, the camera
// and the player of this machine stay as they are. False when the door cannot
// show it now.
s32 EnDoor_OpenForOther(Actor* thisx, PlayState* play, s32 animIndex);
s32 DoorShutter_OpenForOther(Actor* thisx, PlayState* play);
s32 BgOpenShutter_OpenForOther(Actor* thisx, PlayState* play);

#ifdef __cplusplus
}

#include <nlohmann/json.hpp>
#include <string>

namespace WorldSync {
int CurrentCycle();
bool RemoteSwitchOn(int flag);
void RegisterHooks();
void Update();
void OnDisconnect();
void UpdateOffline();
// A save was loaded: it asks the room for its state again.
void OnSaveLoad();
// Consumes a world packet, or returns false and leaves other packets untouched.
bool HandlePacket(const std::string& type, nlohmann::json& payload, size_t bytes);
} // namespace WorldSync
#endif

#endif // MM_ONLINE_WORLD_SYNC_H
