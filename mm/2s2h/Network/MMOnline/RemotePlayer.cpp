#include "MMOnline.h"

#include <cmath>
#include <cstring>
#include <memory>
#include <unordered_map>

#include <libultraship/bridge/consolevariablebridge.h>
#include <spdlog/spdlog.h>

#include "2s2h/NameTag/NameTag.h"
#include "2s2h/Enhancements/FrameInterpolation/FrameInterpolation.h"

#include "objects/gameplay_keep/gameplay_keep.h"

extern "C" {
#include "z64.h"
#include "z64malloc.h"
extern PlayState* gPlayState;
extern ActorOverlay gActorOverlayTable[ACTOR_ID_MAX];
extern PlayerAgeProperties sPlayerAgeProperties[PLAYER_FORM_MAX];
extern s16 gPlayerFormObjectIds[PLAYER_FORM_MAX];
void KaleidoScopeCall_LoadPlayer(void);
void ResourceMgr_UnregisterSkeleton(SkelAnime* skelAnime);
#include "overlays/actors/ovl_En_Elf/z_en_elf.h"
#include "overlays/actors/ovl_En_M_Thunder/z_en_m_thunder.h"
extern EffectBlureInit2 D_8085D30C; // the sword trail of Player_Init
void Player_OverrideBlureColors(PlayState* play, Player* player, s32 colorType, s32 elemDuration);
void EnElf_Draw(Actor* thisx, PlayState* play);
void func_8088F5F4(EnElf* fairy, PlayState* play, s32 sparkleLife);
void EnMThunder_Draw(Actor* thisx, PlayState* play);
}

// Puppets are real ACTOR_PLAYER actors, but they must never run the normal
// Player_Init or Player_Destroy code. Those functions write to gSaveContext,
// spawn Tatl, allocate memory and reset magic. Instead the puppet uses a
// small init that only sets up the skeleton and colliders, and a destroy that
// only unregisters the skeleton. See Puppet_Init and Puppet_Destroy below.

// Which client a puppet actor belongs to. Kept at file scope so the
// MMOnline_IsPuppetActor helper can read it from other translation units.
static std::unordered_map<Actor*, uint32_t> sPuppetClientId;

namespace {

// Do not fill the actor list or the arena with puppets.
constexpr size_t MAX_PUPPETS = 7;
constexpr s32 MAX_LOADED_ACTORS = 240;

// Set while Actor_Spawn runs, so Puppet_Init can report success and use the
// form and mask of the remote player instead of the local player.
bool sPuppetInitOk = false;

// The animations that the player draw code compares with. A puppet gets its
// joints from the packet, so it needs the name only for those.
const char* const sDrawAnims[] = {
    // Goron: drums, idle and punches
    gPlayerAnim_pg_gakkistart, gPlayerAnim_pg_gakkiwait, gPlayerAnim_pg_gakkiplay, gPlayerAnim_pg_wait,
    gPlayerAnim_pg_punchA, gPlayerAnim_pg_punchB, gPlayerAnim_pg_punchC,
    // Zora: guitar, idle, fins
    gPlayerAnim_pz_gakkistart, gPlayerAnim_pz_gakkiplay, gPlayerAnim_pz_wait, gPlayerAnim_pz_bladeon,
    gPlayerAnim_pz_fishswim, gPlayerAnim_pz_jumpAT, gPlayerAnim_pz_jumpATend, gPlayerAnim_pz_swimtowait,
    gPlayerAnim_pz_waterroll,
    // Deku: pipes, shield, petals
    gPlayerAnim_pn_gakkistart, gPlayerAnim_pn_gakkiplay, gPlayerAnim_dl_kokeru, gPlayerAnim_pn_gurd,
    gPlayerAnim_pn_batabata, gPlayerAnim_pn_kakku, gPlayerAnim_pn_kakkufinish, gPlayerAnim_pn_rakkafinish,
    gPlayerAnim_pn_drinkend,
};

// Not a slot of the effect system, so Effect_GetByIndex returns null.
constexpr s32 NO_EFFECT = 0x7FFF;

// What a puppet owns next to its Player actor.
struct PuppetExtras {
    // Tatl. She is not an actor of this game: an EN_ELF actor would take part in
    // the targeting and the hints of the local player.
    EnElf fairy{};
    bool fairyShown = false;
};
std::unordered_map<Actor*, std::unique_ptr<PuppetExtras>> sPuppetExtras;

u8 sSpawnForm = PLAYER_FORM_HUMAN;
u8 sSpawnMask = PLAYER_MASK_NONE;

void Puppet_Update(Actor* actor, PlayState* play);
void Puppet_Destroy(Actor* actor, PlayState* play);
void Puppet_Draw(Actor* actor, PlayState* play);

bool IsFinite(const Vec3f& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

// Returns the actor only when the pointer is still a live puppet. This makes
// stale pointers after a scene change or an engine kill harmless.
Actor* FindLivePuppet(Actor* actor) {
    if (actor == nullptr || gPlayState == nullptr) {
        return nullptr;
    }

    for (Actor* it = gPlayState->actorCtx.actorLists[ACTORCAT_NPC].first; it != nullptr; it = it->next) {
        if (it == actor) {
            if (it->id == ACTOR_PLAYER && it->update == Puppet_Update) {
                return it;
            }
            return nullptr;
        }
    }

    return nullptr;
}

void KillPuppet(Actor*& puppet) {
    Actor* live = FindLivePuppet(puppet);
    if (live != nullptr) {
        Actor_Kill(live);
    }
    puppet = nullptr;
}

// Runs in place of Player_Init. It never reads or writes gSaveContext.
void Puppet_Init(Actor* thisx, PlayState* play) {
    sPuppetInitOk = false;

    Player* player = (Player*)thisx;
    Player* local = GET_PLAYER(play);

    if (local == nullptr || local->ageProperties == nullptr || play->playerInit == nullptr) {
        // The local player is not ready. Spawning now would leave a broken
        // actor, so remove it.
        Actor_Kill(thisx);
        return;
    }

    // Player_InitCommon lives in the player overlay. Make sure it is loaded,
    // the same way PlayerCall_Init does.
    KaleidoScopeCall_LoadPlayer();

    // Use the form that the remote player has. All player skeletons are in
    // the game data, so no object load is needed for another form.
    u8 form = sSpawnForm;
    if (form >= PLAYER_FORM_MAX) {
        form = PLAYER_FORM_HUMAN;
    }

    player->transformation = form;
    player->ageProperties = &sPlayerAgeProperties[form];
    player->modelAnimType = PLAYER_ANIMTYPE_DEFAULT;
    player->modelGroup = PLAYER_MODELGROUP_DEFAULT;
    player->currentBoots = local->currentBoots;
    player->currentShield = local->currentShield;
    player->leftHandType = local->leftHandType;
    player->rightHandType = local->rightHandType;
    player->sheathType = local->sheathType;
    player->currentMask = sSpawnMask < PLAYER_MASK_MAX ? sSpawnMask : (u8)PLAYER_MASK_NONE;
    player->prevMask = player->currentMask;
    player->maskId = player->currentMask;
    player->maskObjectLoadState = 0;
    player->heldItemAction = PLAYER_IA_NONE;
    player->itemAction = PLAYER_IA_NONE;
    player->stateFlags1 = 0;
    player->stateFlags2 = 0;
    player->stateFlags3 = 0;
    player->yaw = thisx->world.rot.y;

    if ((u32)player->transformation >= PLAYER_FORM_MAX) {
        Actor_Kill(thisx);
        return;
    }

    // Each form's meshes live in its own object. Spawn that object for the
    // puppet if the scene has not loaded it yet, so transformed players can be
    // drawn instead of crashing on a missing mesh. If the object is not loaded
    // yet, cancel the spawn instead of drawing through the wrong object.
    s16 formObjectId = gPlayerFormObjectIds[form];
    s32 formObjectSlot = Object_GetSlot(&play->objectCtx, formObjectId);
    if (formObjectSlot == OBJECT_SLOT_NONE) {
        formObjectSlot = Object_SpawnPersistent(&play->objectCtx, formObjectId);
    }
    if (formObjectSlot == OBJECT_SLOT_NONE || !Object_IsLoaded(&play->objectCtx, formObjectSlot)) {
        Actor_Kill(thisx);
        return;
    }
    thisx->objectSlot = (s8)formObjectSlot;

    // Sets up the skeleton, animation and colliders only. No save writes.
    play->playerInit(player, play, gPlayerSkeletons[player->transformation]);

    // The real player gets this buffer in Player_Init. Masks with an animated
    // texture use it, so give the puppet its own buffer.
    player->maskObjectSegment = ZeldaArena_Malloc(0x3800);

    // Build the hand, sheath and waist display lists. Player_Draw uses them,
    // and they are normally set up by Player_SetEquipmentData in Player_Init.
    // Without this the puppet has null display lists and crashes on draw.
    Player_SetEquipmentData(play, player);

    player->prevMask = player->currentMask;
    player->maskId = player->currentMask;

    for (s32& index : player->meleeWeaponEffectIndex) {
        index = NO_EFFECT;
    }

    auto extras = std::make_unique<PuppetExtras>();
    EnElf* fairy = &extras->fairy;
    SkelAnime_Init(play, &fairy->skelAnime, (SkeletonHeader*)&gameplay_keep_Skel_02AF58,
                   (AnimationHeader*)&gameplay_keep_Anim_029140, fairy->jointTable, fairy->morphTable,
                   FAIRY_LIMB_MAX);
    Lights_PointGlowSetInfo(&fairy->lightInfoGlow, 0, 0, 0, 255, 255, 255, 0);
    fairy->lightNodeGlow = LightContext_InsertLight(play, &play->lightCtx, &fairy->lightInfoGlow);
    fairy->disappearTimer = 600;
    sPuppetExtras[thisx] = std::move(extras);

    sPuppetInitOk = true;
}

void FreeTrails(Player* player, PlayState* play) {
    for (s32& index : player->meleeWeaponEffectIndex) {
        if (index != NO_EFFECT) {
            Effect_Destroy(play, index);
            index = NO_EFFECT;
        }
    }
}

// Runs in place of Player_Destroy. It only frees what the puppet owns.
// Magic_Reset would change the local game state.
void Puppet_Destroy(Actor* thisx, PlayState* play) {
    Player* player = (Player*)thisx;

    auto extras = sPuppetExtras.find(thisx);
    if (extras != sPuppetExtras.end()) {
        EnElf* fairy = &extras->second->fairy;
        LightContext_RemoveLight(play, &play->lightCtx, fairy->lightNodeGlow);
        ResourceMgr_UnregisterSkeleton(&fairy->skelAnime);
        sPuppetExtras.erase(extras);
    }
    FreeTrails(player, play);

    ResourceMgr_UnregisterSkeleton(&player->skelAnime);
    ResourceMgr_UnregisterSkeleton(&player->skelAnimeUpper);

    if (player->maskObjectSegment != nullptr) {
        ZeldaArena_Free(player->maskObjectSegment);
        player->maskObjectSegment = nullptr;
    }
}

Actor* SpawnPuppet(uint32_t clientId, MMOnlineClientState& client) {
    if (gPlayState == nullptr || GET_PLAYER(gPlayState) == nullptr) {
        return nullptr;
    }

    if (gPlayState->actorCtx.totalLoadedActors >= MAX_LOADED_ACTORS) {
        SPDLOG_WARN("[MMOnline] Actor list is full, cannot spawn puppet for {}", client.name);
        return nullptr;
    }

    if (!IsFinite(client.posRot.pos)) {
        SPDLOG_WARN("[MMOnline] Bad position from {}, puppet not spawned", client.name);
        return nullptr;
    }

    ActorProfile* profile = gActorOverlayTable[ACTOR_PLAYER].profile;
    if (profile == nullptr) {
        return nullptr;
    }

    // Spawn through the normal actor path, but with the puppet init and with
    // the NPC category. The NPC category keeps GET_PLAYER() on the local
    // player. Restore init, type and objectId right after the spawn, even on
    // failure. objectId is global state: Player_InitCommon resets it to
    // GAMEPLAY_KEEP, which would clobber a transform in progress on the local
    // player. Use GAMEPLAY_KEEP while spawning so Actor_Spawn does not depend
    // on the local transform's object.
    ActorFunc savedInit = profile->init;
    u8 savedType = profile->type;
    s16 savedObjectId = profile->objectId;

    sPuppetInitOk = false;
    sSpawnForm = client.form < PLAYER_FORM_MAX ? client.form : (u8)PLAYER_FORM_HUMAN;
    sSpawnMask = client.currentMask < PLAYER_MASK_MAX ? client.currentMask : (u8)PLAYER_MASK_NONE;

    profile->init = Puppet_Init;
    profile->type = ACTORCAT_NPC;
    profile->objectId = GAMEPLAY_KEEP;

    Actor* actor = Actor_Spawn(&gPlayState->actorCtx, gPlayState, ACTOR_PLAYER, client.posRot.pos.x,
                               client.posRot.pos.y, client.posRot.pos.z, 0, client.posRot.rot.y, 0, 0);

    profile->init = savedInit;
    profile->type = savedType;
    profile->objectId = savedObjectId;

    if (actor == nullptr || !sPuppetInitOk) {
        MMO_DEBUG_LOG("[MMOnline] Could not spawn puppet for {}", client.name);
        return nullptr;
    }

    actor->destroy = Puppet_Destroy;
    actor->update = Puppet_Update;
    actor->draw = Puppet_Draw;
    actor->room = -1;
    actor->flags |= ACTOR_FLAG_UPDATE_CULLING_DISABLED | ACTOR_FLAG_DRAW_CULLING_DISABLED;
    // Keep Tatl and the camera from targeting the puppet.
    actor->flags &= ~ACTOR_FLAG_ATTENTION_ENABLED;
    actor->focus.pos = actor->world.pos;
    actor->focus.rot = actor->shape.rot;

    sPuppetClientId[actor] = clientId;

    NameTagOptions options{};
    options.tag = "mmo_name";
    options.yOffset = 20;
    options.textColor = Color_RGBA8{ 255, 255, 255, 255 };
    NameTag_RegisterForActorWithOptions(actor, client.name.c_str(), options);

    MMO_DEBUG_LOG("[MMOnline] Spawned puppet for {} (client {}) at scene {} local {}", client.name, clientId,
                  client.sceneNum, gPlayState->sceneId);
    return actor;
}

// The item in the hand, when the draw code looks at it: the length of a weapon
// trail, the Deku Stick, the Zora fins and the content of a bottle.
s8 DrawnItem(s8 item) {
    bool weapon = item >= PLAYER_IA_SWORD_MIN && item <= PLAYER_IA_ZORA_BOOMERANG;
    bool bottle = item >= PLAYER_IA_BOTTLE_MIN && item <= PLAYER_IA_BOTTLE_FAIRY;
    return weapon || bottle ? item : (s8)PLAYER_IA_NONE;
}

void UpdateAnimation(Player* player, const MMOnlinePoseState& pose) {
    SkelAnime* skelAnime = &player->skelAnime;

    if (pose.anim == 0 || pose.anim > std::size(sDrawAnims)) {
        skelAnime->animation = (void*)gPlayerAnim_link_normal_wait_free;
        // Non-human forms draw a worn mask only after frame 10.
        skelAnime->curFrame = 10.0f;
        return;
    }

    skelAnime->animation = (void*)sDrawAnims[pose.anim - 1];
    // The draw code looks the frame up in tables that end at the last frame.
    skelAnime->curFrame = std::clamp(pose.animFrame, 0.0f, (f32)Animation_GetLastFrame(skelAnime->animation));
    if (skelAnime->animation == (void*)gPlayerAnim_pg_gakkiwait) {
        // Here they are the frame of each drum, up to 8.
        for (f32& value : player->unk_B10) {
            value = std::clamp(value, 0.0f, 8.0f);
        }
    }
}

// The draw of the puppet adds the points of the trail. The effect system has few
// slots, so the puppet only holds them while a trail is visible.
void UpdateTrails(Player* player, PlayState* play, const MMOnlinePoseState& pose) {
    bool swing = pose.swing != 0;
    bool fins = player->transformation == PLAYER_FORM_ZORA && (pose.flags1 & PLAYER_STATE1_8000000);
    bool spin = (pose.flags3 & PLAYER_STATE3_100000) != 0;

    // Never STATE_1: in that state the draw also puts the sword in the attack
    // list, and the hit would count for this machine too.
    player->meleeWeaponState = swing ? PLAYER_MELEE_WEAPON_STATE_MINUS_1 : PLAYER_MELEE_WEAPON_STATE_0;
    player->meleeWeaponAnimation = pose.swingAnim;
    player->unk_ADD = pose.combo;

    if (!swing && !fins && !spin) {
        for (WeaponInfo& info : player->meleeWeaponInfo) {
            info.active = false;
        }
        EffectBlure* blure = (EffectBlure*)Effect_GetByIndex(player->meleeWeaponEffectIndex[0]);
        EffectBlure* blure2 = (EffectBlure*)Effect_GetByIndex(player->meleeWeaponEffectIndex[1]);
        if ((blure == nullptr || blure->numElements == 0) && (blure2 == nullptr || blure2->numElements == 0)) {
            FreeTrails(player, play);
        }
        return;
    }

    bool isNew = false;
    for (s32 i = 0; i < 2; i++) {
        s32& index = player->meleeWeaponEffectIndex[i];
        if (index == NO_EFFECT) {
            Effect_Add(play, &index, EFFECT_BLURE2, 0, 0, &D_8085D30C);
            if (Effect_GetByIndex(index) == nullptr) {
                index = NO_EFFECT;
            }
            isNew = true;
        }
    }

    if (Effect_GetByIndex(player->meleeWeaponEffectIndex[0]) == nullptr ||
        Effect_GetByIndex(player->meleeWeaponEffectIndex[1]) == nullptr) {
        // No free slot. The draw skips the trail.
        return;
    }

    // The long trail of the Zora swim is blue.
    bool swimTrail = pose.trailDuration >= 8 && player->transformation != PLAYER_FORM_DEKU;
    EffectBlure* blure = (EffectBlure*)Effect_GetByIndex(player->meleeWeaponEffectIndex[0]);
    if (isNew || blure->elemDuration != pose.trailDuration) {
        Player_OverrideBlureColors(play, player, swimTrail ? 1 : 0, swimTrail ? 8 : 4);
    }
}

void UpdateFairy(PuppetExtras& extras, PlayState* play, const MMOnlineFairyState& state) {
    EnElf* fairy = &extras.fairy;

    if (!state.visible || !IsFinite(state.pos)) {
        extras.fairyShown = false;
        Lights_PointGlowSetInfo(&fairy->lightInfoGlow, 0, 0, 0, 255, 255, 255, 0);
        return;
    }

    // Follow with the same delay as the puppet, so she keeps her place beside it.
    Vec3f& pos = fairy->actor.world.pos;
    if (!extras.fairyShown || Math_Vec3f_DistXYZ(&pos, (Vec3f*)&state.pos) > 500.0f) {
        pos = state.pos;
    } else {
        pos.x += (state.pos.x - pos.x) * 0.5f;
        pos.y += (state.pos.y - pos.y) * 0.5f;
        pos.z += (state.pos.z - pos.z) * 0.5f;
    }
    extras.fairyShown = true;

    fairy->actor.shape.rot.y = state.yaw;
    Actor_SetScale(&fairy->actor, state.scale);
    fairy->innerColor = { (f32)state.inner.r, (f32)state.inner.g, (f32)state.inner.b, 255.0f };
    fairy->outerColor = { (f32)state.outer.r, (f32)state.outer.g, (f32)state.outer.b, 0.0f };
    fairy->timer++;
    SkelAnime_Update(&fairy->skelAnime);
    Lights_PointGlowSetInfo(&fairy->lightInfoGlow, pos.x, pos.y, pos.z, 255, 255, 255, state.glowRadius);
    if (state.sparkles && state.scale > 0.0f) {
        func_8088F5F4(fairy, play, 16);
    }
}

void Puppet_Update(Actor* actor, PlayState* play) {
    if (actor == nullptr || play == nullptr || MMOnline::Instance == nullptr) {
        return;
    }

    auto mapping = sPuppetClientId.find(actor);
    if (mapping == sPuppetClientId.end()) {
        Actor_Kill(actor);
        return;
    }

    auto it = MMOnline::Instance->clients.find(mapping->second);
    // Never show a puppet for this machine's own client, even if the server
    // marks the entry wrong after a reconnect.
    bool isSelf = mapping->second == MMOnline::Instance->ownClientId;
    if (it == MMOnline::Instance->clients.end() || !it->second.online || it->second.self || isSelf ||
        it->second.sceneNum != play->sceneId) {
        MMO_DEBUG_LOG("[MMOnline] Dropping puppet for client {}: found={} online={} self={} scene={} local={}",
                      mapping->second, it != MMOnline::Instance->clients.end(),
                      it != MMOnline::Instance->clients.end() ? it->second.online : false,
                      it != MMOnline::Instance->clients.end() ? (it->second.self || isSelf) : false,
                      it != MMOnline::Instance->clients.end() ? it->second.sceneNum : -1, play->sceneId);
        Actor_Kill(actor);
        return;
    }

    MMOnlineClientState& client = it->second;
    Player* player = (Player*)actor;

    // A different form needs a different skeleton. Kill the actor and let
    // RefreshPuppets spawn it again with the new form.
    if (client.form < PLAYER_FORM_MAX && client.form != player->transformation) {
        MMO_DEBUG_LOG("[MMOnline] Form of {} changed to {}, respawning puppet", client.name, client.form);
        Actor_Kill(actor);
        return;
    }

    // Keep the last good position when the packet holds bad data.
    if (IsFinite(client.posRot.pos)) {
        Vec3f target = client.posRot.pos;
        f32 dx = target.x - actor->world.pos.x;
        f32 dy = target.y - actor->world.pos.y;
        f32 dz = target.z - actor->world.pos.z;

        // Snap when the gap is large, for example after a teleport.
        if ((dx * dx + dy * dy + dz * dz) > (2000.0f * 2000.0f)) {
            actor->world.pos = target;
        } else {
            actor->world.pos.x += dx * 0.5f;
            actor->world.pos.y += dy * 0.5f;
            actor->world.pos.z += dz * 0.5f;
        }

        actor->prevPos = actor->world.pos;
        actor->focus.pos = actor->world.pos;
    }

    actor->velocity = gZeroVec3f;

    // Copy the whole shape rotation: the x spin of a Goron roll and the z tilt
    // on a slope are part of the pose.
    actor->shape.rot = client.posRot.rot;
    actor->world.rot.y = client.posRot.rot.y;
    actor->focus.rot = actor->shape.rot;

    // Form-specific draw state. The puppet has no game logic of its own, so it
    // takes the values that Player_Draw reads for the remote player:
    //  - Deku flower: burrow depth (sink), spin effect position.
    //  - Goron roll: ball, charge aura, trail afterimages.
    //  - Zora: fins, barrier, body tilt.
    const MMOnlinePoseState& pose = client.pose;
    actor->shape.yOffset = pose.sink;
    player->unk_ABC = pose.sink;
    std::copy(std::begin(pose.values), std::end(pose.values), player->unk_B10);
    std::copy(std::begin(pose.scales), std::end(pose.scales), player->arr_AF0);
    player->unk_B8A = pose.twist;
    player->unk_B08 = pose.stretch;
    player->unk_B0C = pose.length;
    player->headLimbRot = pose.headRot;
    player->upperLimbRot = pose.upperRot;
    // Nothing moves the puppet by its velocity. The draw opens and closes the
    // Deku petals with it.
    actor->velocity.y = pose.velocityY;
    player->unk_B86[0] = pose.rollAngle;
    player->unk_B86[1] = pose.spikes;
    player->unk_B28 = pose.rollAxis;
    player->unk_AAA = pose.tilt;
    player->unk_B62 = pose.barrier;
    player->unk_B8E = pose.barrierRoll;
    player->av1.actionVar1 = (s8)pose.charge;
    // The draw records one trail copy only when this kind is set, and then
    // clears it. Update sets it again each frame, as the remote does.
    player->unk_3D0.unk_00 = pose.trail;
    func_80122C20(play, &player->unk_3D0);

    // Held item and state flags before Player_SetModels: that builds the shield
    // model and the Zora fin blade from them.
    player->heldItemAction = DrawnItem(pose.heldItem);
    player->itemAction = DrawnItem(pose.item);
    player->stateFlags1 = (player->stateFlags1 & ~MMOnline::DrawStateFlags1) |
                          (pose.flags1 & MMOnline::DrawStateFlags1);
    player->stateFlags3 = (player->stateFlags3 & ~MMOnline::DrawStateFlags3) |
                          (pose.flags3 & MMOnline::DrawStateFlags3);

    // Copy the remote pose straight into the skeleton. The table belongs to
    // this actor, and limbCount comes from this actor, so the copy stays in
    // bounds.
    if (player->skelAnime.jointTable != nullptr) {
        s32 limbCount = player->skelAnime.limbCount;
        if (limbCount > (s32)PLAYER_LIMB_MAX) {
            limbCount = (s32)PLAYER_LIMB_MAX;
        }
        if (limbCount > 0) {
            std::memcpy(player->skelAnime.jointTable, client.joints, sizeof(Vec3s) * limbCount);
        }
    }

    player->skelAnime.prevTransl = client.prevTransl;

    // Only use model groups this machine can draw. Masks need their own
    // object, so the puppet always shows no mask.
    if (client.modelGroup < PLAYER_MODELGROUP_MAX) {
        player->modelGroup = client.modelGroup;
        // Rebuild the display lists for the new model group, so the puppet
        // keeps drawing after the remote player changes form or equipment.
        Player_SetModels(player, (PlayerModelGroup)player->modelGroup);
    }

    // The shield model comes from this field. The sword is read from the save
    // file during the draw, see Puppet_Draw.
    if (client.shield < PLAYER_SHIELD_MAX) {
        player->currentShield = client.shield;
    }

    player->currentMask = client.currentMask < PLAYER_MASK_MAX ? client.currentMask : (u8)PLAYER_MASK_NONE;
    player->prevMask = player->currentMask;
    player->maskId = player->currentMask;
    player->maskObjectLoadState = 0;

    UpdateAnimation(player, pose);
    UpdateTrails(player, play, pose);

    auto extras = sPuppetExtras.find(actor);
    if (extras != sPuppetExtras.end()) {
        UpdateFairy(*extras->second, play, client.fairy);
    }
}

} // namespace

// Tells other modules (such as GameInteractor) whether an actor is a puppet.
// This replaces the old MMOnline_PuppetUpdateFunc pointer comparison.
extern "C" bool MMOnline_IsPuppetActor(Actor* actor) {
    if (actor == nullptr || actor->id != ACTOR_PLAYER) {
        return false;
    }
    if (sPuppetClientId.find(actor) == sPuppetClientId.end()) {
        return false;
    }
    return actor->update == Puppet_Update;
}

// Called by the Deku Flower actor. The flower only follows the local player,
// so this lets it react to a remote player in Deku form too. It returns the
// nearest puppet at the flower, with the same distances the flower checks for
// the local player: xz distance, height above the flower, and standing on it.
// Standing on it is the game's own floor check: the floor under the puppet is
// the collision of the flower, as the floor check of the local player is.
extern "C" Player* MMOnline_RemoteDekuAtFlower(PlayState* play, Actor* flower, f32* xzDist, f32* heightRel,
                                               s32* onTop) {
    constexpr f32 REACH_XZ = 30.0f;
    constexpr f32 REACH_Y = 60.0f;

    if (play == nullptr || flower == nullptr || MMOnline::Instance == nullptr ||
        MMOnline::Instance->clients.empty()) {
        return nullptr;
    }

    Player* best = nullptr;
    f32 bestDistSq = REACH_XZ * REACH_XZ;
    f32 bestDy = 0.0f;

    for (Actor* actor = play->actorCtx.actorLists[ACTORCAT_NPC].first; actor != nullptr; actor = actor->next) {
        if (actor->id != ACTOR_PLAYER || actor->update != Puppet_Update) {
            continue;
        }

        Player* puppet = (Player*)actor;
        if (puppet->transformation != PLAYER_FORM_DEKU) {
            continue;
        }

        f32 dx = actor->world.pos.x - flower->world.pos.x;
        f32 dy = actor->world.pos.y - flower->world.pos.y;
        f32 dz = actor->world.pos.z - flower->world.pos.z;
        f32 distSq = dx * dx + dz * dz;
        if (distSq > bestDistSq || dy < -REACH_Y || dy > REACH_Y) {
            continue;
        }

        best = puppet;
        bestDistSq = distSq;
        bestDy = dy;
    }

    if (best == nullptr) {
        return nullptr;
    }

    if (xzDist != nullptr) {
        *xzDist = sqrtf(bestDistSq);
    }
    if (heightRel != nullptr) {
        *heightRel = bestDy;
    }
    if (onTop != nullptr) {
        // The local player is on top of the flower when the floor under it is
        // the flower collision. Ask the floor raycast for the puppet position.
        Vec3f probe = best->actor.world.pos;
        probe.y += 5.0f;
        CollisionPoly* floorPoly = nullptr;
        s32 floorBgId = BGCHECK_SCENE;
        BgCheck_EntityRaycastFloor5(&play->colCtx, &floorPoly, &floorBgId, &best->actor, &probe);
        *onTop = (floorBgId == ((DynaPolyActor*)flower)->bgId);
    }

    return best;
}

// Called by the player code before the local player dives into a Deku Flower.
// It reads the packets and not the puppets, so it has no lag of their movement
// and also works when the other players are not shown.
extern "C" s32 MMOnline_IsDekuFlowerTaken(PlayState* play, Player* player, s32 onlyFirst) {
    constexpr f32 REACH_XZ = 40.0f;
    constexpr f32 REACH_Y = 60.0f;

    MMOnline* online = MMOnline::Instance;
    if (online == nullptr || !online->isConnected || play == nullptr || player == nullptr ||
        player->transformation != PLAYER_FORM_DEKU) {
        return false;
    }

    // The player can stand at the edge, so measure from the middle of the flower.
    Vec3f center = player->actor.world.pos;
    if (player->actor.floorBgId != BGCHECK_SCENE) {
        DynaPolyActor* flower = DynaPoly_GetActor(&play->colCtx, player->actor.floorBgId);
        if (flower != nullptr) {
            center = flower->actor.world.pos;
        }
    }

    for (const auto& [clientId, client] : online->clients) {
        if (client.self || clientId == online->ownClientId || !client.online || !client.isSaveLoaded ||
            client.sceneNum != play->sceneId || client.form != PLAYER_FORM_DEKU ||
            (onlyFirst && clientId > online->ownClientId)) {
            continue;
        }
        // From the start of the dive until the launch, the player is drawn below
        // its position.
        const Vec3f& pos = client.posRot.pos;
        if (client.pose.sink < 0.0f && std::hypot(pos.x - center.x, pos.z - center.z) < REACH_XZ &&
            std::abs(pos.y - center.y) < REACH_Y) {
            return true;
        }
    }
    return false;
}

u8 MMOnline::DrawAnimIndex(const void* animation) {
    if (animation != nullptr) {
        for (size_t i = 0; i < std::size(sDrawAnims); i++) {
            if (strcmp((const char*)animation, sDrawAnims[i]) == 0) {
                return (u8)(i + 1);
            }
        }
    }
    return 0;
}

// Sets the matrix as Actor_Draw does, then draws. The frame interpolation finds
// the effect again by the puppet and the id.
static void DrawEffectActor(Player* puppet, int id, Actor* actor, PlayState* play, ActorFunc draw) {
    FrameInterpolation_RecordOpenChild(puppet, id);
    Matrix_SetTranslateRotateYXZ(actor->world.pos.x, actor->world.pos.y, actor->world.pos.z, &actor->shape.rot);
    Matrix_Scale(actor->scale.x, actor->scale.y, actor->scale.z, MTXMODE_APPLY);
    draw(actor, play);
    FrameInterpolation_RecordCloseChild();
}

static void DrawPuppetFairy(Player* puppet, PlayState* play) {
    auto extras = sPuppetExtras.find(&puppet->actor);
    if (extras == sPuppetExtras.end() || !extras->second->fairyShown) {
        return;
    }
    Actor* fairy = &extras->second->fairy.actor;
    // The draw hides a fairy that is very close to a first-person camera.
    SkinMatrix_Vec3fMtxFMultXYZ(&play->viewProjectionMtxF, &fairy->world.pos, &fairy->projectedPos);
    DrawEffectActor(puppet, 100, fairy, play, EnElf_Draw);
}

static void DrawPuppetThunder(Player* puppet, PlayState* play, const std::vector<MMOnlineThunderState>& list) {
    Player* local = GET_PLAYER(play);
    if (local == nullptr) {
        return;
    }

    // The draw puts the charge light on the sword of the local player.
    MtxF savedHand = local->leftHandMf;
    local->leftHandMf = puppet->leftHandMf;
    for (size_t i = 0; i < list.size(); i++) {
        const MMOnlineThunderState& state = list[i];
        if (!IsFinite(state.pos)) {
            continue;
        }
        EnMThunder effect{};
        effect.actor.world.pos = state.pos;
        effect.actor.shape.rot = state.rot;
        Actor_SetScale(&effect.actor, state.scale);
        effect.scroll = state.scroll;
        effect.alphaFrac = state.alpha;
        effect.unk1B0 = state.charge;
        effect.chargingAlpha = state.chargeAlpha;
        effect.subtype = state.subtype;
        effect.type = state.type;

        DrawEffectActor(puppet, 101 + (int)i, &effect.actor, play, EnMThunder_Draw);
    }
    local->leftHandMf = savedHand;
}

// Draws the hookshot chain of a remote player, from the hand height of the
// puppet to the tip that the authority sent. The chain display list lives in
// gameplay_keep, so no extra object is needed. This uses OPEN_DISPS, whose
// frame interpolation functions must be at file scope, not in an anonymous
// namespace.
void DrawPuppetHookChain(Player* puppet, PlayState* play, const Vec3f& tip) {
    // Do not use rightHandWorld: the player draw does not fill it when the
    // puppet is off screen. Use the actor position at hand height instead.
    Vec3f start = puppet->actor.world.pos;
    start.y += 35.0f;
    f32 dx = start.x - tip.x;
    f32 dy = start.y - tip.y;
    f32 dz = start.z - tip.z;
    f32 xz = sqrtf((dx * dx) + (dz * dz));
    f32 len = sqrtf((dx * dx) + (dy * dy) + (dz * dz));

    // Ignore a tip that is stale, too far away, or still at the hand. A
    // hookshot at rest must not draw a chain of a few units.
    if (len < 25.0f || len > 4000.0f) {
        return;
    }

    OPEN_DISPS(play->state.gfxCtx);
    Gfx_SetupDL25_Opa(play->state.gfxCtx);
    Matrix_Translate(tip.x, tip.y, tip.z, MTXMODE_NEW);
    Matrix_RotateYS(Math_Atan2S(dx, dz), MTXMODE_APPLY);
    Matrix_RotateXS(Math_Atan2S(-dy, xz), MTXMODE_APPLY);
    Matrix_Scale(0.015f, 0.015f, len * 0.01f, MTXMODE_APPLY);
    MATRIX_FINALIZE_AND_LOAD(POLY_OPA_DISP++, play->state.gfxCtx);
    gSPDisplayList(POLY_OPA_DISP++, (Gfx*)gHookshotChainDL);
    CLOSE_DISPS(play->state.gfxCtx);
}

namespace {

// The player draw code reads the sword from the save file, and the puppet has
// no save of its own. Put the remote sword in the save for this one draw and
// put the local value back right after it.
//
// Safety rules:
//  - Only the sword bits are touched. The shield comes from the puppet's own
//    currentShield field, so the shield bits stay as they are.
//  - The restore runs in a destructor, so an early return or a reset can not
//    leave the remote sword in the local save.
//  - The swap is skipped when the save is not in normal gameplay, and when the
//    two values are already equal. In both cases the save is not touched.
struct SaveSwordSwap {
    u16 savedEquipment = 0;
    bool active = false;

    explicit SaveSwordSwap(u8 sword) {
        if (gSaveContext.gameMode != GAMEMODE_NORMAL) {
            return;
        }

        if ((u8)GET_CUR_EQUIP_VALUE(EQUIP_TYPE_SWORD) == sword) {
            return;
        }

        savedEquipment = gSaveContext.save.saveInfo.equips.equipment;
        SET_EQUIP_VALUE(EQUIP_TYPE_SWORD, sword);
        active = true;
    }

    ~SaveSwordSwap() {
        if (active) {
            gSaveContext.save.saveInfo.equips.equipment = savedEquipment;
        }
    }
};

void Puppet_Draw(Actor* actor, PlayState* play) {
    if (actor == nullptr || play == nullptr || MMOnline::Instance == nullptr) {
        return;
    }

    auto mapping = sPuppetClientId.find(actor);
    if (mapping == sPuppetClientId.end()) {
        return;
    }

    auto it = MMOnline::Instance->clients.find(mapping->second);
    if (it == MMOnline::Instance->clients.end()) {
        return;
    }

    u8 sword = it->second.sword;
    u8 shield = it->second.shield;
    if (sword > EQUIP_VALUE_SWORD_GILDED) {
        sword = EQUIP_VALUE_SWORD_NONE;
    }
    if (shield >= PLAYER_SHIELD_MAX) {
        shield = PLAYER_SHIELD_NONE;
    }

    {
        // The guard restores the local sword when it leaves this block.
        SaveSwordSwap swap(sword);
        PlayerCall_Draw(actor, play);
    }

    DrawPuppetFairy((Player*)actor, play);
    DrawPuppetThunder((Player*)actor, play, it->second.thunder);

    // Draw the hookshot chain after the body, when the remote has a hookshot
    // out. The chain is at the actor position, because the draw of a puppet
    // does not fill its hand matrices when it is off screen.
    if (it->second.hookActive) {
        DrawPuppetHookChain((Player*)actor, play, it->second.hookTip);
    }

    // Log only when the drawn values change, to keep the log small. The local
    // save values are read here, after the restore.
    static std::map<uint32_t, u32> sLastDrawValues;
    u32 key = ((u32)sword << 8) | shield;
    u32& last = sLastDrawValues[mapping->second];
    if (last != key) {
        last = key;
        MMO_DEBUG_LOG("[MMOnline] Puppet draw client {}: sword {} shield {} local save sword {} shield {}",
                      mapping->second, sword, shield, (int)GET_CUR_EQUIP_VALUE(EQUIP_TYPE_SWORD),
                      (int)GET_CUR_EQUIP_VALUE(EQUIP_TYPE_SHIELD));
    }
}

} // namespace

void MMOnline::RefreshPuppets() {
    if (gPlayState == nullptr || !IsSaveLoaded()) {
        RemovePuppets();
        return;
    }

    // The show-players toggle also hides the other players in a cutscene, so
    // the cutscene camera never shows a puppet.
    bool showOthers = CVarGetInteger(MMOnlineCVar::ShowOtherPlayers, 1) != 0 &&
                      gPlayState->csCtx.state == CS_STATE_IDLE;
    s16 localScene = gPlayState->sceneId;

    size_t puppetCount = 0;
    for (auto& [clientId, client] : clients) {
        if (FindLivePuppet(client.puppet) != nullptr) {
            puppetCount++;
        }
    }

    for (auto& [clientId, client] : clients) {
        // Treat this machine's own client as self, even if the server flag is
        // wrong. Otherwise a reconnect can spawn a puppet of yourself.
        bool isSelf = client.self || clientId == ownClientId;
        bool shouldBeVisible =
            showOthers && client.online && !isSelf && client.isSaveLoaded && client.sceneNum == localScene;

        if (!shouldBeVisible) {
            if (FindLivePuppet(client.puppet) != nullptr) {
                MMO_DEBUG_LOG("[MMOnline] Removed puppet for {} (client {})", client.name, clientId);
            }
            KillPuppet(client.puppet);
            continue;
        }

        if (FindLivePuppet(client.puppet) == nullptr) {
            // The actor is gone (scene change or engine kill). Drop the stale
            // pointer before it can be used.
            client.puppet = nullptr;

            if (puppetCount >= MAX_PUPPETS) {
                continue;
            }

            client.puppet = SpawnPuppet(clientId, client);
            if (client.puppet != nullptr) {
                puppetCount++;
            }
        }
    }
}

void MMOnline::KillPuppetForClient(uint32_t clientId) {
    auto it = clients.find(clientId);
    if (it != clients.end()) {
        if (FindLivePuppet(it->second.puppet) != nullptr) {
            MMO_DEBUG_LOG("[MMOnline] Removed puppet for {} (client {})", it->second.name, clientId);
        }
        KillPuppet(it->second.puppet);
    }
}

void MMOnline::RemovePuppets() {
    for (auto& [clientId, client] : clients) {
        // Do not touch actor memory when there is no actor context.
        if (client.puppet != nullptr && gPlayState != nullptr) {
            Actor* live = FindLivePuppet(client.puppet);
            if (live != nullptr) {
                Actor_Kill(live);
            }
        }
        client.puppet = nullptr;
    }

    sPuppetClientId.clear();
}

void MMOnline::OnPuppetActorKilled(Actor* actor) {
    if (actor == nullptr) {
        return;
    }

    auto mapping = sPuppetClientId.find(actor);
    if (mapping == sPuppetClientId.end()) {
        return;
    }

    uint32_t clientId = mapping->second;
    sPuppetClientId.erase(mapping);

    MMO_DEBUG_LOG("[MMOnline] Puppet actor killed (client {})", clientId);

    auto client = clients.find(clientId);
    if (client != clients.end() && client->second.puppet == actor) {
        client->second.puppet = nullptr;
    }

    NameTag_RemoveAllForActor(actor);
}
