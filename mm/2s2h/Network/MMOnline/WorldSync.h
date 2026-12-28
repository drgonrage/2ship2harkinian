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
// Another player is on the Stone Tower or in its temple, and shares its inversion.
s32 MMOnline_IsStoneTowerInUse(void);
// The last one of these switches that changed was changed by another player, so its camera is not for this one.
s32 MMOnline_IsSwitchChangeRemote(s32 firstFlag, s32 count);
// The same for the last one of them that was turned on. A machine that turns its switch off again by
// itself does that in every game, so only turning it on says who used it.
s32 MMOnline_IsSwitchUsedByOther(s32 firstFlag, s32 count);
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
// The player of this game gave Koume the potion. The server writes down who it was.
void MMOnline_OnKoumeSaved(void);
// `frames` is -1 for a torch that does not go out.
void MMOnline_OnTorchLit(Actor* torch, s32 frames);
// Another player in this scene still has this character. It leaves when it loads after somebody has seen
// it, so it stays only for the players who were here. This keeps it for one who comes later.
s32 MMOnline_IsActiveForOthers(Actor* actor);
// True while a character starts here that the scene only placed for another player. The entrance is the one
// of that player, but the event flags can have changed since then, so it must not leave because of them.
s32 MMOnline_IsGuestStarting(void);
// Pamela starts inside the house. True when somebody else is here already: she may be outside for them, so
// the shared flag of that must not change yet.
s32 MMOnline_LeavesPamelaFlag(void);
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
#include <vector>

namespace WorldSync {
int CurrentCycle();
bool RemoteSwitchOn(int flag);
// The player who changed this switch last, or 0 when it was this one or nobody here knows.
uint32_t RemoteSwitchClient(int flag);
void RegisterHooks();
void Update();
void OnDisconnect();
// This player is away with Cremia. The others hear it, also when they come later.
void SendCartOut();
void UpdateOffline();
// A save was loaded: it asks the room for its state again.
void OnSaveLoad();
// The part of the save that only this player has, for the player save on the server (PlayerSave.h).
nlohmann::json CaptureOwn();
// Puts it into the save. Returns the names of the parts that were different.
std::vector<std::string> RestoreOwn(const nlohmann::json& own);
// The inventory is from a server save that does not say which rewards the player had.
void CountBottles();
// For QuestTest: the next item comes from this character.
void SetTestGiver(int actorId);
// False while an item is on its way: its flag is on, but the save does not have it yet.
bool IsSettled();
// Consumes a world packet, or returns false and leaves other packets untouched.
bool HandlePacket(const std::string& type, nlohmann::json& payload, size_t bytes);
} // namespace WorldSync
#endif

#endif // MM_ONLINE_WORLD_SYNC_H
