#ifndef MM_ONLINE_ACTOR_SYNC_H
#define MM_ONLINE_ACTOR_SYNC_H
#ifdef __cplusplus

#include <cstdint>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

extern "C" {
#include "z64.h"
}

// Reads and writes the skeletons and the AI state of an actor. Used for the
// enemies and the NPCs of the authority client.
namespace ActorSync {

// Plain data as text for a packet. DecodeBytes fails when the size is different.
std::string EncodeBytes(const void* data, size_t size);
bool DecodeBytes(const nlohmann::json& value, void* data, size_t size);

// The animation of one SkelAnime of an actor.
struct Skeleton {
    s16 limbCount = 0;
    std::vector<Vec3s> joints;

    // The rest is only sent for actors whose AI state is synced. It lets the
    // local animation go on from the same frame.
    bool hasPlayback = false;
    std::string animation; // the path of the asset
    s64 update = 0;        // a number from SharedCodeTable.c
    u8 mode = 0;
    f32 startFrame = 0.0f;
    f32 endFrame = 0.0f;
    f32 animLength = 0.0f;
    f32 curFrame = 0.0f;
    f32 playSpeed = 0.0f;
    f32 morphWeight = 0.0f;
    f32 morphRate = 0.0f;
    std::vector<Vec3s> morph;
};

// The AI state of an enemy: its current action and the data of that action.
struct Behavior {
    bool valid = false;
    u32 layoutId = 0;
    // Numbers from SharedCodeTable.c.
    s64 actionFunc = 0;
    s64 draw = 0;
    u32 flags = 0;
    bool hasChild = false;
    std::vector<u8> data;
    std::vector<u32> colliderFlags;
};

// A number that is the same for two clients only when their SharedCodeTable.c is
// the same. The AI state names its functions by their place in that list. The
// compiler and the system do not matter.
uint32_t TableId();

nlohmann::json SkeletonsToJson(Actor* actor, bool withPlayback);
std::vector<Skeleton> SkeletonsFromJson(const nlohmann::json& list);
// Copies the pose, and the playback state when `playback` is set. Returns true
// when every skeleton of the actor was set.
bool ApplySkeletons(Actor* actor, const std::vector<Skeleton>& skeletons, bool playback);
// True when the actor shows this pose now. Only for the debug log.
bool HasPose(Actor* actor, const std::vector<Skeleton>& skeletons);

// Null when the state of this enemy or NPC is not synced.
nlohmann::json BehaviorToJson(Actor* actor);
Behavior BehaviorFromJson(const nlohmann::json& value, s16 actorId);
// Changes nothing and returns false when the state does not fit this copy.
// False until the actor has made its skeleton. Some do that in their first update.
bool HasSkeleton(Actor* actor);
bool ApplyBehavior(Actor* actor, const Behavior& behavior, const std::vector<Skeleton>& skeletons);
// Keeps an NPC solid in a frame in which its update does not run.
void SetNpcCollision(Actor* actor);

// Its action function, or null for an enemy without synced AI.
const void* CurrentAction(Actor* actor);
// A player blocked its attack with a shield.
bool HasBounced(Actor* actor);
// True when something hit the enemy and its update has not handled it yet. Only
// known for enemies whose AI state is synced.
bool HasPendingHit(Actor* actor);
// True when HasPendingHit and HasPlayerContact do not work for this enemy, because
// its own code reports its hits.
bool ReportsHits(Actor* actor);
// True when the enemy touched or hit the player of this machine.
bool HasPlayerContact(Actor* actor);

// A hit on one collider element of an enemy, for a rescue (see the README).
struct RescueHit {
    int collider = 0; // index in the layout of the enemy
    int element = 0;  // index in a collider with more than one element
    u32 dmgFlags = 0;
    u8 damage = 0;
    u8 damageEffect = 0;
};
// The copy of an enemy that holds another player does not update here. This puts
// its colliders that can be hit into the collision check of this frame.
void SetRescueCollision(Actor* actor);
// Takes the hit that the collision check of the last frame found on those
// colliders, and clears it. False when there was none.
bool TakeRescueHit(Actor* actor, RescueHit& hit);
// Puts a hit of another machine on the enemy, so that its next update reacts to it
// like to a hit of the local player. The element must stay valid until then.
bool PutRescueHit(Actor* actor, const RescueHit& hit, ColliderElement* from, Actor* attacker);
// True when the AI may look at a remote player in place of the local one. The
// enemies with synced AI state qualify, because none of them grabs the player.
bool CanTargetPuppet(Actor* actor);

void RegisterHooks();

} // namespace ActorSync

#endif // __cplusplus
#endif // MM_ONLINE_ACTOR_SYNC_H
