#include "MMOnline.h"
#include "EnvironmentSync.h"
#include "BossSync.h"

#include <cmath>
#include <cstring>
#include <memory>
#include <unordered_map>

#include <libultraship/bridge/consolevariablebridge.h>
#include <spdlog/spdlog.h>

#include "2s2h/NameTag/NameTag.h"
#include "2s2h/Enhancements/FrameInterpolation/FrameInterpolation.h"

#include "objects/gameplay_keep/gameplay_keep.h"
#include "objects/object_horse_link_child/object_horse_link_child.h"

extern "C" {
#include "z64.h"
#include "z64malloc.h"
extern PlayState* gPlayState;
extern ActorOverlay gActorOverlayTable[ACTOR_ID_MAX];
extern PlayerAgeProperties sPlayerAgeProperties[PLAYER_FORM_MAX];
extern s16 gPlayerFormObjectIds[PLAYER_FORM_MAX];
void KaleidoScopeCall_LoadPlayer(void);
s32 func_8083FBC4(PlayState* play, Player* player);
void ResourceMgr_UnregisterSkeleton(SkelAnime* skelAnime);
#include "overlays/actors/ovl_En_Elf/z_en_elf.h"
#include "overlays/actors/ovl_En_M_Thunder/z_en_m_thunder.h"
#include "overlays/actors/ovl_En_Arrow/z_en_arrow.h"
#include "overlays/actors/ovl_En_Boom/z_en_boom.h"
#include "overlays/actors/ovl_En_Bom/z_en_bom.h"
#include "overlays/actors/ovl_En_Bom_Chu/z_en_bom_chu.h"
#include "overlays/actors/ovl_En_Bombf/z_en_bombf.h"
#include "overlays/actors/ovl_En_Clear_Tag/z_en_clear_tag.h"
#include "overlays/actors/ovl_Arrow_Fire/z_arrow_fire.h"
#include "overlays/actors/ovl_Arrow_Ice/z_arrow_ice.h"
#include "overlays/actors/ovl_Arrow_Light/z_arrow_light.h"
#include "overlays/effects/ovl_Effect_Ss_Hitmark/z_eff_ss_hitmark.h"
extern EffectBlureInit2 D_8085D30C; // the sword trail of Player_Init
void Player_OverrideBlureColors(PlayState* play, Player* player, s32 colorType, s32 elemDuration);
void EnElf_Draw(Actor* thisx, PlayState* play);
void func_8088F5F4(EnElf* fairy, PlayState* play, s32 sparkleLife);
void EnMThunder_Draw(Actor* thisx, PlayState* play);
void EnArrow_Draw(Actor* thisx, PlayState* play);
void EnBom_Draw(Actor* thisx, PlayState* play);
void EnBomChu_Draw(Actor* thisx, PlayState* play);
void EnBombf_Draw(Actor* thisx, PlayState* play);
void ArrowFire_Draw(Actor* thisx, PlayState* play);
void ArrowIce_Draw(Actor* thisx, PlayState* play);
void ArrowLight_Draw(Actor* thisx, PlayState* play);

// The fuse of the powder keg (z_en_bom.c). The game has one, because it has one keg.
typedef struct {
    Vec3f pos;
    Vec3f velocity;
    s16 rotY;
    s16 rotX;
} PowderKegFuseSegment;
extern PowderKegFuseSegment sPowderKegFuseSegments[16];
void func_80872648(PlayState* play, Vec3f* arg1);
}

// Puppets are real ACTOR_PLAYER actors, but they must never run the normal
// Player_Init or Player_Destroy code. Those functions write to gSaveContext,
// spawn Tatl, allocate memory and reset magic. Instead the puppet uses a
// small init that only sets up the skeleton and colliders, and a destroy that
// only unregisters the skeleton. See Puppet_Init and Puppet_Destroy below.

// Which client a puppet actor belongs to. Kept at file scope so the
// MMOnline_IsPuppetActor helper can read it from other translation units.
static std::unordered_map<Actor*, uint32_t> sPuppetClientId;

s32 MMOnline_ObjectSlotOrKeep(PlayState* play, s16 objectId) {
    ObjectContext* objectCtx = &play->objectCtx;
    for (s32 i = 0; i < objectCtx->numEntries; i++) {
        if (objectCtx->slots[i].id == objectId) {
            return i;
        }
    }
    return objectCtx->mainKeepSlot;
}

s32 MMOnline_AddObjectForTest(PlayState* play, s16 objectId) {
    ObjectContext* objectCtx = &play->objectCtx;
    s32 slot = Object_GetSlot(objectCtx, objectId);
    if (slot > OBJECT_SLOT_NONE && objectCtx->slots[slot].id != 0 && ABS_ALT(objectCtx->slots[slot].id) == objectId) {
        return slot;
    }
    // Room for the objects of the next room too.
    constexpr s32 KEEP_FREE = 12;
    slot = objectCtx->numEntries;
    if (slot >= (s32)ARRAY_COUNT(objectCtx->slots) - KEEP_FREE) {
        return OBJECT_SLOT_NONE;
    }
    // As Object_SpawnPersistent, but numPersistentEntries stays. Nothing is copied:
    // the port has the data by name.
    objectCtx->slots[slot].id = objectId;
    objectCtx->slots[slot + 1].segment = objectCtx->slots[slot].segment;
    objectCtx->numEntries++;
    return slot;
}

Color_RGBA8 NameTagColor(const MMOnlineClientState& client) {
    return client.isPaused ? Color_RGBA8{ 80, 160, 255, 255 } : Color_RGBA8{ 255, 255, 255, 255 };
}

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
    gPlayerAnim_clink_normal_okarina_walk,
};

// Not a slot of the effect system, so Effect_GetByIndex returns null.
constexpr s32 NO_EFFECT = 0x7FFF;

// The copy of an arrow, a nut or a bomb of a remote player. It is only for the
// draw: not an actor of this game, so it hits nothing and nobody can pick it up.
struct PuppetShot {
    MMOnlineShotState state;
    bool seen = false;
    union Copy {
        EnArrow arrow;
        EnBom bomb;
        EnBomChu chu;
        EnBombf flower;
    } copy{};
    union Magic {
        Actor actor;
        ArrowFire fire;
        ArrowIce ice;
        ArrowLight light;
    } magic{};
    bool hasSkeleton = false;
    s32 trail[2] = { NO_EFFECT, NO_EFFECT };
    PowderKegFuseSegment fuse[16]{};
    // The burning end of the fuse, known after the first draw.
    bool hasFuseTip = false;
};

// What a puppet owns next to its Player actor.
struct PuppetExtras {
    // Tatl. She is not an actor of this game: an EN_ELF actor would take part in
    // the targeting and the hints of the local player.
    EnElf fairy{};
    bool fairyShown = false;
    // The thrown Zora fins, by their params. The player draw looks at them to hide
    // the fins on the arms. They are not actors of this game, so they hit nothing.
    EnBoom fins[2]{};
    bool finShown[2] = {};
    s32 finTrail[2] = { NO_EFFECT, NO_EFFECT };
    std::unordered_map<u32, std::unique_ptr<PuppetShot>> shots;
    // Epona. Not an actor of this game either: the local player could get on an
    // EN_HORSE. Only the transform of `horseActor` is used, by the skin draw.
    Actor horseActor{};
    Skin horseSkin{};
    bool horseReady = false;
    bool horseShown = false;
    bool horseJumping = false;
    s8 horseObjectSlot = OBJECT_SLOT_NONE;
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

    // The slot of the form's object, else gameplay_keep: the meshes come from the
    // game data by name, not from the slot. Adding a slot here would break the
    // object slots of the scene, see MMOnline_ObjectSlotOrKeep.
    s32 formObjectSlot = MMOnline_ObjectSlotOrKeep(play, gPlayerFormObjectIds[form]);
    if (formObjectSlot <= OBJECT_SLOT_NONE || !Object_IsLoaded(&play->objectCtx, formObjectSlot)) {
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
    // It also loads the movement of the puppet's form and boots (run speed,
    // gravity, deceleration) into the global REGs that the local player moves by:
    // a Deku puppet made everyone else walk like a Deku. Keep the local ones.
    static s16 sSavedRegs[ARRAY_COUNT(gRegEditor->data)];
    memcpy(sSavedRegs, gRegEditor->data, sizeof(sSavedRegs));
    Player_SetEquipmentData(play, player);
    memcpy(gRegEditor->data, sSavedRegs, sizeof(sSavedRegs));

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

void FreeShot(PuppetShot& shot, PlayState* play) {
    if (shot.hasSkeleton) {
        ResourceMgr_UnregisterSkeleton(&shot.copy.arrow.arrow.skelAnime);
    }
    for (s32 index : shot.trail) {
        if (index != NO_EFFECT) {
            Effect_Destroy(play, index);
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
        for (s32 index : extras->second->finTrail) {
            if (index != NO_EFFECT) {
                Effect_Destroy(play, index);
            }
        }
        for (auto& [id, shot] : extras->second->shots) {
            FreeShot(*shot, play);
        }
        if (extras->second->horseReady) {
            ResourceMgr_UnregisterSkeleton(&extras->second->horseSkin.skelAnime);
            Skin_Free(&play->state, &extras->second->horseSkin);
        }
        sPuppetExtras.erase(extras);
    }
    for (auto& mark : play->footprintInfo) {
        if (mark.actor == thisx)
            mark.flags |= FOOTMARK_FLAG_1;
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
    options.textColor = NameTagColor(client);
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
    return weapon || bottle || item == PLAYER_IA_OCARINA ? item : (s8)PLAYER_IA_NONE;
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

void UpdateHorse(PuppetExtras& extras, PlayState* play, const MMOnlineHorseState& state) {
    extras.horseShown = false;
    if (!state.visible || !IsFinite(state.pos)) {
        return;
    }

    if (!extras.horseReady) {
        // Her object, or gameplay_keep, see MMOnline_ObjectSlotOrKeep.
        s32 slot = MMOnline_ObjectSlotOrKeep(play, OBJECT_HORSE_LINK_CHILD);
        if (slot <= OBJECT_SLOT_NONE || !Object_IsLoaded(&play->objectCtx, slot)) {
            return;
        }
        extras.horseObjectSlot = (s8)slot;
        Skin_Init(&play->state, &extras.horseSkin, (SkeletonHeader*)gEponaSkel, (AnimationHeader*)gEponaIdleAnim);
        extras.horseReady = true;
    }

    SkelAnime& skel = extras.horseSkin.skelAnime;
    if ((size_t)skel.limbCount != state.joints.size() || skel.jointTable == nullptr) {
        return;
    }
    memcpy(skel.jointTable, state.joints.data(), state.joints.size() * sizeof(Vec3s));
    extras.horseActor.world.pos = state.pos;
    extras.horseActor.shape.rot = state.rot;
    Actor_SetScale(&extras.horseActor, state.scale);
    extras.horseJumping = state.jumping;
    extras.horseShown = true;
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

void UpdateFins(PuppetExtras& extras, Player* player, PlayState* play, const MMOnlineFinState (&states)[2]) {
    player->zoraBoomerangActor = nullptr;
    for (int i = 0; i < 2; i++) {
        const MMOnlineFinState& state = states[i];
        EnBoom* fin = &extras.fins[i];
        s32& trail = extras.finTrail[i];
        bool wasShown = extras.finShown[i];
        bool shown = state.active && IsFinite(state.pos);

        extras.finShown[i] = shown;
        fin->actor.child = nullptr;

        EffectBlure* blure = (EffectBlure*)Effect_GetByIndex(trail);
        if (trail != NO_EFFECT && ((shown && !wasShown) || (!shown && (blure == nullptr || blure->numElements == 0)))) {
            // A new throw must not draw a line from the end of the last one.
            Effect_Destroy(play, trail);
            trail = NO_EFFECT;
        }
        if (!shown) {
            continue;
        }

        if (trail == NO_EFFECT && !wasShown) {
            // The same trail as in EnBoom_Init.
            EffectBlureInit1 init{};
            const u8 alpha[4] = { 255, 64, 0, 0 };
            u8* colors[4] = { init.p1StartColor, init.p2StartColor, init.p1EndColor, init.p2EndColor };
            for (int k = 0; k < 4; k++) {
                colors[k][0] = 255;
                colors[k][1] = 255;
                colors[k][2] = 100;
                colors[k][3] = alpha[k];
            }
            init.elemDuration = 8;
            Effect_Add(play, &trail, EFFECT_BLURE1, 0, 0, &init);
            if (Effect_GetByIndex(trail) == nullptr) {
                trail = NO_EFFECT;
            }
        }

        fin->actor.params = i;
        fin->actor.world.pos = state.pos;
        fin->actor.world.rot = state.rot;
        fin->unk_1CD = state.spin;
        if (player->zoraBoomerangActor == nullptr) {
            player->zoraBoomerangActor = &fin->actor;
        } else {
            player->zoraBoomerangActor->child = &fin->actor;
        }
    }
}

void SetColor(u8 (&out)[4], u8 r, u8 g, u8 b, u8 a) {
    out[0] = r;
    out[1] = g;
    out[2] = b;
    out[3] = a;
}

void AddShotTrail(PlayState* play, s32& trail, EffectBlureInit2& init) {
    Effect_Add(play, &trail, EFFECT_BLURE2, 0, 0, &init);
    if (Effect_GetByIndex(trail) == nullptr) {
        trail = NO_EFFECT; // all slots are taken
    }
}

// The parts of EnArrow_Init and EnBomChu_Init that the draw needs.
void InitShot(PuppetShot& shot, PlayState* play) {
    const MMOnlineShotState& state = shot.state;

    if (state.kind == MMOnlineShotKind::Arrow && ARROW_IS_ARROW(state.type)) {
        EnArrow* arrow = &shot.copy.arrow;
        SkelAnime_Init(play, &arrow->arrow.skelAnime, (SkeletonHeader*)&gameplay_keep_Skel_014560,
                       (AnimationHeader*)&gameplay_keep_Anim_0128BC, arrow->arrow.jointTable,
                       arrow->arrow.jointTable, ARROW_LIMB_MAX);
        shot.hasSkeleton = true;

        static const Color_RGBA8 PRIM[] = {
            { 255, 255, 170, 255 }, { 255, 200, 0, 255 }, { 170, 255, 255, 255 }, { 255, 255, 170, 255 }
        };
        static const Color_RGBA8 ENV[] = {
            { 0, 150, 0, 0 }, { 255, 0, 0, 0 }, { 0, 100, 255, 0 }, { 255, 255, 0, 0 }
        };
        int color = ARROW_IS_MAGICAL(state.type) ? state.type - ARROW_TYPE_FIRE + 1 : 0;
        EffectBlureInit2 init{};
        init.flags = EFFECT_BLURE_ELEMENT_FLAG_4;
        SetColor(init.p1StartColor, 0, 255, 200, 255);
        SetColor(init.p2StartColor, 0, 255, 255, 255);
        SetColor(init.p1EndColor, 0, 255, 200, 0);
        SetColor(init.p2EndColor, 0, 255, 255, 0);
        init.elemDuration = state.type == ARROW_TYPE_NORMAL_HORSE ? 4 : 16;
        init.drawMode = EFF_BLURE_DRAW_MODE_SIMPLE_ALT_COLORS;
        init.altPrimColor = PRIM[color];
        init.altEnvColor = ENV[color];
        AddShotTrail(play, shot.trail[0], init);
    } else if (state.kind == MMOnlineShotKind::Bombchu) {
        EffectBlureInit2 init{};
        SetColor(init.p1StartColor, 250, 0, 0, 250);
        SetColor(init.p2StartColor, 200, 0, 0, 130);
        SetColor(init.p1EndColor, 150, 0, 0, 100);
        SetColor(init.p2EndColor, 100, 0, 0, 50);
        init.elemDuration = 16;
        init.drawMode = EFF_BLURE_DRAW_MODE_SIMPLE;
        AddShotTrail(play, shot.trail[0], init);
        AddShotTrail(play, shot.trail[1], init);
    } else if (state.kind == MMOnlineShotKind::Bomb && state.type == 1) {
        PowderKegFuseSegment saved[16];
        std::memcpy(saved, sPowderKegFuseSegments, sizeof(saved));
        Vec3f pos = state.pos;
        func_80872648(play, &pos);
        std::memcpy(shot.fuse, sPowderKegFuseSegments, sizeof(saved));
        std::memcpy(sPowderKegFuseSegments, saved, sizeof(saved));
    }
}

// The arrow stops: it sticks, or falls down.
void UpdateArrowHit(PuppetShot& shot, PlayState* play, bool wasHit, bool hadBounced) {
    const MMOnlineShotState& state = shot.state;
    if (!shot.hasSkeleton || !state.hit) {
        return;
    }
    SkelAnime* skelAnime = &shot.copy.arrow.arrow.skelAnime;
    if (!wasHit) {
        Vec3f pos = state.pos;
        EffectSsHitmark_SpawnCustomScale(play, EFFECT_HITMARK_WHITE, 150, &pos);
    }
    if (!wasHit || hadBounced != state.bounced) {
        Animation_PlayOnce(skelAnime, (AnimationHeader*)(state.bounced ? &gameplay_keep_Anim_012860
                                                                       : &gameplay_keep_Anim_0128BC));
    }
    SkelAnime_Update(skelAnime);
}

// The sparks and the smoke of a burning fuse, as in EnBom_Update.
void BurnFuse(PuppetShot& shot, PlayState* play) {
    if (shot.state.kind != MMOnlineShotKind::Bomb || shot.state.hit || !shot.hasFuseTip) {
        return;
    }
    Vec3f pos = shot.copy.bomb.actor.home.pos;
    if (!IsFinite(pos)) {
        return;
    }
    Vec3f zero = { 0.0f, 0.0f, 0.0f };
    Vec3f dustAccel = { 0.0f, 0.2f, 0.0f };
    Color_RGBA8 white = { 255, 255, 255, 255 };
    Color_RGBA8 sparkPrim = { 255, 255, 150, 255 };
    Color_RGBA8 sparkEnv = { 255, 0, 0, 0 };
    if ((play->gameplayFrames % 2) == 0) {
        // The other spark functions read the actor that the spark moves with.
        EffectSsGSpk_SpawnNoAccel(play, nullptr, &pos, &zero, &zero, &sparkPrim, &sparkEnv, 100, 5);
    }
    pos.y += 3.0f;
    func_800B0DE0(play, &pos, &zero, &dustAccel, &white, &white, 50, 5);
}

void UpdateShots(PuppetExtras& extras, PlayState* play, const std::vector<MMOnlineShotState>& states) {
    for (const MMOnlineShotState& state : states) {
        if (!IsFinite(state.pos) || !IsFinite(state.magicPos)) {
            continue;
        }
        std::unique_ptr<PuppetShot>& shot = extras.shots[state.id];
        if (shot != nullptr && shot->state.kind != state.kind) {
            FreeShot(*shot, play);
            shot = nullptr;
        }
        bool isNew = shot == nullptr;
        if (isNew) {
            shot = std::make_unique<PuppetShot>();
        }
        bool wasHit = shot->state.hit;
        bool hadBounced = shot->state.bounced;
        shot->state = state;
        shot->seen = true;
        if (isNew) {
            InitShot(*shot, play);
        }
        if (state.kind == MMOnlineShotKind::Arrow) {
            UpdateArrowHit(*shot, play, wasHit, hadBounced);
        }
        BurnFuse(*shot, play);
    }

    for (auto it = extras.shots.begin(); it != extras.shots.end();) {
        if (!it->second->seen) {
            FreeShot(*it->second, play);
            it = extras.shots.erase(it);
        } else {
            it->second->seen = false;
            ++it;
        }
    }
}

void ShowShotEvents(PlayState* play, std::vector<MMOnlineShotEvent>& events) {
    for (const MMOnlineShotEvent& event : events) {
        Vec3f pos = event.pos;
        if (!IsFinite(pos)) {
            continue;
        }
        bool hasRoom = play->actorCtx.totalLoadedActors < MAX_LOADED_ACTORS;
        auto spawn = [&](s16 id, s16 rotZ, s32 params) {
            if (hasRoom) {
                gMMOnlineSpawnsRemoteShot = true;
                Actor_Spawn(&play->actorCtx, play, id, pos.x, pos.y, pos.z, 0, 0, rotZ, params);
                gMMOnlineSpawnsRemoteShot = false;
            }
        };
        switch (event.effect) {
            case MMOnlineShotEffect::Explosion:
                spawn(ACTOR_EN_CLEAR_TAG, 0, CLEAR_TAG_PARAMS(CLEAR_TAG_SMALL_EXPLOSION));
                break;
            case MMOnlineShotEffect::BigExplosion:
                spawn(ACTOR_EN_CLEAR_TAG, 0, CLEAR_TAG_PARAMS(CLEAR_TAG_LARGE_EXPLOSION));
                break;
            case MMOnlineShotEffect::WetBomb:
                EffectSsGRipple_Spawn(play, &pos, 70, 500, 0);
                EffectSsGRipple_Spawn(play, &pos, 70, 500, 10);
                pos.y += 10.0f;
                EffectSsGSplash_Spawn(play, &pos, nullptr, nullptr, 1, 500);
                spawn(ACTOR_EN_CLEAR_TAG, 1, CLEAR_TAG_PARAMS(CLEAR_TAG_SMOKE));
                break;
            case MMOnlineShotEffect::Flash:
                EffectSsStone1_Spawn(play, &pos, 0);
                break;
            case MMOnlineShotEffect::IceFloe:
                // A real platform, so this player can stand on it too.
                spawn(ACTOR_BG_ICEFLOE, 0, 300);
                break;
            default:
                break;
        }
        if (event.sfxId != 0) {
            SoundSource_PlaySfxAtFixedWorldPos(play, &pos, 30, event.sfxId);
        }
    }
    events.clear();
}

// Reproduce the sender's steps and water effects at the interpolated position.
// ActorShadow_DrawFeet checks each foot against the actual imprintable surface.
void ShowMovementEffects(Player* player, PlayState* play, MMOnlineClientState& client) {
    auto& actor = player->actor;
    auto& pose = client.pose;
    auto fx = pose.effects;
    pose.effects = {};
    if (client.roomNum != play->roomCtx.curRoom.num || pose.sceneLayer != (s16)gSaveContext.sceneLayer)
        return;

    Vec3f probe = actor.world.pos;
    probe.y += 30.0f;
    s32 bgId = BGCHECK_SCENE;
    actor.floorHeight = BgCheck_EntityRaycastFloor5(&play->colCtx, &actor.floorPoly, &bgId, &actor, &probe);
    actor.floorBgId = bgId;
    actor.depthInWater = pose.waterDepth;
    if (fx.foot)
        actor.shape.unk_17 = fx.foot;
    if (CVarGetInteger("gMMOnline.DebugEnvironmentTest", 0) == 14 && gSaveContext.fileNum >= 0xFE &&
        (fx.foot || fx.dust || fx.ripple || fx.bubbles || fx.splash))
        SPDLOG_INFO("[MMOnline] Test movement foot {} dust {} ripple {} bubbles {} splash {} ears {}",
                    fx.foot, fx.dust, fx.ripple, fx.bubbles, fx.splash, pose.bunnyEars.x);
    if (fx.dust && actor.isDrawn) {
        player->floorSfxOffset = (fx.dust == 2 ? NA_SE_PL_WALK_SNOW : NA_SE_PL_WALK_GROUND) - SFX_FLAG;
        func_8083FBC4(play, player);
    }
    Vec3f pos = actor.world.pos;
    if (pose.waterDepth > 0) {
        for (int i = 0; i < fx.bubbles; i++)
            EffectSsBubble_Spawn(play, &pos, 20.0f, 10.0f, 20.0f, 0.13f);
    }
    if (fx.ripple || fx.splash) {
        WaterBox* water = nullptr;
        pos.y += 20.0f;
        if (BgCheck_GetWaterSurfaceNoBgIdAlt(play, &play->colCtx, pos.x, pos.z, &pos.y, &water)) {
            if (fx.ripple)
                EffectSsGRipple_Spawn(play, &pos, 100, 500, 0);
            if (fx.splash)
                EffectSsGSplash_Spawn(play, &pos, nullptr, nullptr, fx.splashType, fx.splash);
        }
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
        actor->world.pos = EnvironmentSync::PlaceRider(
            client, actor->world.pos,
            client.motion.Position(actor->world.pos, client.posRot.pos, RemoteMotion::Now()));
        actor->prevPos = actor->world.pos;
        actor->focus.pos = actor->world.pos;
    }

    actor->velocity = gZeroVec3f;

    // In Twinmold's arena, a player with the Giant's Mask is ten times the size of
    // the arena of the other.
    if (play->sceneId == SCENE_INISIE_BS) {
        f32 scale = 0.01f * (client.inGiantArena ? 10.0f : 1.0f) * (Boss02_IsGiantSpace() ? 0.1f : 1.0f);
        Actor_SetScale(actor, scale);
    }

    // Copy the whole shape rotation: the x spin of a Goron roll and the z tilt
    // on a slope are part of the pose.
    actor->shape.rot = client.posRot.rot;
    actor->world.rot.y = client.posRot.rot.y;
    actor->focus.rot = actor->shape.rot;
    CartSync::PlacePlayer(client, actor);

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
    player->stateFlags2 = (player->stateFlags2 & ~PLAYER_STATE2_8) | (pose.noise ? PLAYER_STATE2_8 : 0);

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
    player->skelAnime.movementFlags = pose.movementFlags;
    ShowMovementEffects(player, play, client);

    // Only use model groups this machine can draw.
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
        UpdateHorse(*extras->second, play, client.horse);
        UpdateFins(*extras->second, player, play, client.fins);
        UpdateShots(*extras->second, play, client.shots);
    }
    ShowShotEvents(play, client.shotEvents);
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

// Her eye, as EnHorse_OverrideLimbDraw draws it, without the blink.
static s32 PuppetHorse_OverrideLimbDraw(Actor* actor, PlayState* play, s32 limbIndex, Skin* skin) {
    if (limbIndex == 13) {
        OPEN_DISPS(play->state.gfxCtx);
        gSPSegment(POLY_OPA_DISP++, 0x08, (uintptr_t)Lib_SegmentedToVirtual((void*)gEponaEyeOpenTex));
        CLOSE_DISPS(play->state.gfxCtx);
    }
    return true;
}

// Test aid: how many puppets have Epona to draw.
extern "C" int MMOnline_DebugPuppetHorses(void) {
    int count = 0;
    for (const auto& [actor, extras] : sPuppetExtras) {
        count += (extras->horseReady && extras->horseShown) ? 1 : 0;
    }
    return count;
}

static void DrawPuppetHorse(Player* puppet, PlayState* play) {
    auto it = sPuppetExtras.find(&puppet->actor);
    if (it == sPuppetExtras.end() || !it->second->horseReady || !it->second->horseShown) {
        return;
    }
    PuppetExtras& extras = *it->second;
    s32 slot = extras.horseObjectSlot;
    if (slot <= OBJECT_SLOT_NONE || !Object_IsLoaded(&play->objectCtx, slot)) {
        return;
    }

    FrameInterpolation_RecordOpenChild(puppet, 300);
    OPEN_DISPS(play->state.gfxCtx);
    gSPSegment(POLY_OPA_DISP++, 0x06, (uintptr_t)play->objectCtx.slots[slot].segment);
    CLOSE_DISPS(play->state.gfxCtx);
    Gfx_SetupDL25_Opa(play->state.gfxCtx);
    func_80138258(&extras.horseActor, play, &extras.horseSkin, NULL, PuppetHorse_OverrideLimbDraw,
                  !extras.horseJumping);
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

static void DrawPuppetBubbles(Player* puppet, PlayState* play, const std::vector<MMOnlineBubbleState>& list) {
    for (size_t i = 0; i < list.size(); i++) {
        const MMOnlineBubbleState& state = list[i];
        if (!IsFinite(state.pos) || state.size <= 0.0f) {
            continue;
        }
        // Without an actionFunc the draw does not set up the hit of the bubble.
        EnArrow bubble{};
        bubble.actor.params = ARROW_TYPE_DEKU_BUBBLE;
        bubble.actor.world.pos = state.pos;
        bubble.actor.shape.rot = state.rot;
        bubble.actor.speed = state.speed;
        Actor_SetScale(&bubble.actor, 1.0f);
        bubble.bubble.unk_144 = state.size;

        DrawEffectActor(puppet, 110 + (int)i, &bubble.actor, play, EnArrow_Draw);
    }
}

static void AddTrailPoint(s32 trail, Vec3f p1, Vec3f p2) {
    EffectBlure* blure = (EffectBlure*)Effect_GetByIndex(trail);
    if (blure != nullptr) {
        Vec3f world1;
        Vec3f world2;
        Matrix_MultVec3f(&p1, &world1);
        Matrix_MultVec3f(&p2, &world2);
        EffectBlure_AddVertex(blure, &world1, &world2);
    }
}

static void PlaceShot(Actor* copy, const MMOnlineShotState& state, PlayState* play) {
    copy->world.pos = state.pos;
    copy->shape.rot = state.rot;
    copy->world.rot.y = state.yaw;
    copy->speed = state.speed;
    copy->velocity.y = state.velocityY;
    Actor_SetScale(copy, state.scale);
    SkinMatrix_Vec3fMtxFMultXYZ(&play->viewProjectionMtxF, &copy->world.pos, &copy->projectedPos);
}

static void DrawArrow(Player* puppet, int id, PuppetShot& shot, PlayState* play) {
    const MMOnlineShotState& state = shot.state;
    EnArrow* arrow = &shot.copy.arrow;
    PlaceShot(&arrow->actor, state, play);
    arrow->actor.params = state.type;
    arrow->unk_260 = (u8)state.timer;
    arrow->unk_261 = (state.hit ? 1 : 0) | (state.bounced ? 2 : 0);
    if (ARROW_IS_ARROW(state.type) && !shot.hasSkeleton) {
        return;
    }

    if (!state.hidden) {
        // Without an actionFunc the draw does not set up the hit.
        DrawEffectActor(puppet, id, &arrow->actor, play, EnArrow_Draw);
    }
    if (shot.trail[0] != NO_EFFECT && !state.hit && state.speed > 0.0f) {
        Matrix_Push();
        Matrix_SetTranslateRotateYXZ(state.pos.x, state.pos.y, state.pos.z, &arrow->actor.shape.rot);
        Matrix_Scale(state.scale, state.scale, state.scale, MTXMODE_APPLY);
        AddTrailPoint(shot.trail[0], { 400.0f, 400.0f, 0.0f }, { -400.0f, 400.0f, 0.0f });
        Matrix_Pop();
    }

    if (!state.magic || !ARROW_IS_MAGICAL(state.type)) {
        return;
    }
    // The effect takes its place from the arrow. It only asks if the arrow lives.
    arrow->actor.update = EnArrow_Draw;
    auto fill = [&](auto* effect) {
        effect->radius = state.magicRadius;
        effect->height = state.magicHeight;
        effect->alpha = state.magicAlpha;
        effect->timer = state.magicTimer;
        effect->actor.parent = &arrow->actor;
        effect->actor.world.pos = state.magicPos;
        effect->actor.shape.rot = state.magicRot;
        Actor_SetScale(&effect->actor, 0.01f);
    };
    switch (state.type) {
        case ARROW_TYPE_FIRE:
            fill(&shot.magic.fire);
            DrawEffectActor(puppet, id + 1, &shot.magic.actor, play, ArrowFire_Draw);
            break;
        case ARROW_TYPE_ICE:
            fill(&shot.magic.ice);
            DrawEffectActor(puppet, id + 1, &shot.magic.actor, play, ArrowIce_Draw);
            break;
        default:
            fill(&shot.magic.light);
            DrawEffectActor(puppet, id + 1, &shot.magic.actor, play, ArrowLight_Draw);
            break;
    }
}

static void DrawBomb(Player* puppet, int id, PuppetShot& shot, PlayState* play) {
    const MMOnlineShotState& state = shot.state;
    EnBom* bomb = &shot.copy.bomb;
    PlaceShot(&bomb->actor, state, play);
    bomb->actor.id = ACTOR_EN_BOM;
    bomb->actor.params = BOMB_TYPE_BODY;
    bomb->isPowderKeg = state.type == 1;
    bomb->timer = state.timer;
    bomb->unk_1F4 = state.glow;
    bomb->unk_1FA = state.roll;

    if (!bomb->isPowderKeg) {
        DrawEffectActor(puppet, id, &bomb->actor, play, EnBom_Draw);
    } else {
        // Each keg has its own fuse, also one of the local player.
        PowderKegFuseSegment saved[16];
        std::memcpy(saved, sPowderKegFuseSegments, sizeof(saved));
        std::memcpy(sPowderKegFuseSegments, shot.fuse, sizeof(saved));
        DrawEffectActor(puppet, id, &bomb->actor, play, EnBom_Draw);
        std::memcpy(shot.fuse, sPowderKegFuseSegments, sizeof(saved));
        std::memcpy(sPowderKegFuseSegments, saved, sizeof(saved));
    }
    shot.hasFuseTip = true;
}

static void DrawBombchu(Player* puppet, int id, PuppetShot& shot, PlayState* play) {
    const MMOnlineShotState& state = shot.state;
    EnBomChu* chu = &shot.copy.chu;
    PlaceShot(&chu->actor, state, play);
    chu->timer = state.timer;
    chu->visualJitter =
        state.hit ? 0.0f
                  : (5.0f + Rand_ZeroOne() * 3.0f) * Math_SinS(((s32)(Rand_ZeroOne() * 0x200) + 0x3000) * state.timer);
    DrawEffectActor(puppet, id, &chu->actor, play, EnBomChu_Draw);

    if (!state.hit) {
        Matrix_Push();
        Matrix_SetTranslateRotateYXZ(state.pos.x, state.pos.y, state.pos.z, &chu->actor.shape.rot);
        AddTrailPoint(shot.trail[0], { 0.0f, 7.0f, -6.0f }, { 12.0f, 0.0f, -5.0f });
        AddTrailPoint(shot.trail[1], { 0.0f, 7.0f, -6.0f }, { -12.0f, 0.0f, -5.0f });
        Matrix_Pop();
    }
}

static void DrawPuppetShots(Player* puppet, PlayState* play) {
    auto extras = sPuppetExtras.find(&puppet->actor);
    if (extras == sPuppetExtras.end()) {
        return;
    }
    for (auto& [shotId, shot] : extras->second->shots) {
        int id = 1000 + (int)(shotId % 1000) * 2;
        switch (shot->state.kind) {
            case MMOnlineShotKind::Arrow:
                DrawArrow(puppet, id, *shot, play);
                break;
            case MMOnlineShotKind::Bomb:
                DrawBomb(puppet, id, *shot, play);
                break;
            case MMOnlineShotKind::Bombchu:
                DrawBombchu(puppet, id, *shot, play);
                break;
            default: {
                EnBombf* flower = &shot->copy.flower;
                PlaceShot(&flower->actor, shot->state, play);
                flower->actor.params = ENBOMBF_0;
                flower->unk_200 = shot->state.glow;
                DrawEffectActor(puppet, id, &flower->actor, play, EnBombf_Draw);
                break;
            }
        }
    }
}

// EnBoom_Draw without the hit.
static void DrawFin(Actor* actor, PlayState* play, s32 trail) {
    bool left = actor->params == ZORA_BOOMERANG_LEFT;
    Vec3f tip = { -960.0f, 0.0f, 0.0f };
    Vec3f base = { 960.0f, 0.0f, 0.0f };
    Vec3f tipPos;
    Vec3f basePos;

    OPEN_DISPS(play->state.gfxCtx);

    Matrix_Translate(actor->world.pos.x, actor->world.pos.y, actor->world.pos.z, MTXMODE_NEW);
    Matrix_Scale(0.01f, 0.01f, 0.01f, MTXMODE_APPLY);
    Matrix_RotateYS(actor->world.rot.y, MTXMODE_APPLY);
    Matrix_RotateZS(left ? -0x1F40 : 0x1F40, MTXMODE_APPLY);
    Matrix_RotateXS(actor->world.rot.x, MTXMODE_APPLY);
    Matrix_MultVec3f(&tip, &tipPos);
    Matrix_MultVec3f(&base, &basePos);

    EffectBlure* blure = (EffectBlure*)Effect_GetByIndex(trail);
    if (blure != nullptr) {
        EffectBlure_AddVertex(blure, &tipPos, &basePos);
    }

    Gfx_SetupDL25_Opa(play->state.gfxCtx);
    Matrix_RotateYS((s16)(((EnBoom*)actor)->unk_1CD * 0x2EE0), MTXMODE_APPLY);
    MATRIX_FINALIZE_AND_LOAD(POLY_OPA_DISP++, play->state.gfxCtx);
    gSPDisplayList(POLY_OPA_DISP++, (Gfx*)(left ? gameplay_keep_DL_06FE20 : gameplay_keep_DL_06FF68));

    CLOSE_DISPS(play->state.gfxCtx);
}

static void DrawPuppetFins(Player* puppet, PlayState* play) {
    auto extras = sPuppetExtras.find(&puppet->actor);
    if (extras == sPuppetExtras.end()) {
        return;
    }
    for (int i = 0; i < 2; i++) {
        if (extras->second->finShown[i]) {
            FrameInterpolation_RecordOpenChild(puppet, 120 + i);
            DrawFin(&extras->second->fins[i].actor, play, extras->second->finTrail[i]);
            FrameInterpolation_RecordCloseChild();
        }
    }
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

// The name is above the head that was just drawn, in every form and pose.
void PlaceNameTag(Player* player, float& height) {
    // From the point that Player_PostLimbDrawGameplay sets in the head to the top of the head.
    constexpr float HEAD_TOP[PLAYER_FORM_MAX] = { 14.0f, 14.0f, 12.0f, 8.0f, 8.0f };
    constexpr float BUNNY_EARS = 6.0f;
    // A rolled up Goron and a Deku in a flower are drawn without a head.
    constexpr float NO_HEAD_HEIGHT = 40.0f;

    const Actor& actor = player->actor;
    const float size = std::abs(actor.scale.y) / 0.01f;
    const float neck = player->bodyPartsPos[PLAYER_BODYPART_HEAD].y;
    float top = NO_HEAD_HEIGHT * size;
    if (actor.focus.pos.y != actor.world.pos.y && player->transformation < PLAYER_FORM_MAX) {
        top = std::max(actor.focus.pos.y, neck) + HEAD_TOP[player->transformation] * size - actor.world.pos.y;
        if (player->currentMask == PLAYER_MASK_BUNNY) {
            top += BUNNY_EARS * size;
        }
    }
    if (!std::isfinite(top)) {
        return;
    }
    // Up at once, but slowly down: the head bobs with every step.
    height = top > height ? top : height + (top - height) * 0.2f;
    NameTag_SetHeightForActor(&player->actor, height);
}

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
        // The renderer has one shared pair of ears. Leave the local spring simulation intact.
        Vec3s* ears = MMOnline_BunnyEarRotation();
        Vec3s localRotation = *ears;
        *ears = it->second.pose.bunnyEars;
        // The draw moves it into the head, see PlaceNameTag.
        actor->focus.pos = actor->world.pos;
        if (!HideoutSync::DrawKafei(it->second, (Player*)actor, play)) {
            PlayerCall_Draw(actor, play);
        }
        *ears = localRotation;
    }
    PlaceNameTag((Player*)actor, it->second.nameTagHeight);
    NameTag_SetIconsForActor(actor, MMOnline::Instance->NameTagIcons(it->first));

    DrawPuppetHorse((Player*)actor, play);
    DrawPuppetFairy((Player*)actor, play);
    DrawPuppetThunder((Player*)actor, play, it->second.thunder);
    DrawPuppetBubbles((Player*)actor, play, it->second.bubbles);
    DrawPuppetFins((Player*)actor, play);
    DrawPuppetShots((Player*)actor, play);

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
    // The players on the ride with Cremia see each other on the cart, and nobody else
    // does (CartSync::ShowsPlayer).
    bool showOthers =
        CVarGetInteger(MMOnlineCVar::ShowOtherPlayers, 1) != 0 && gPlayState->csCtx.state == CS_STATE_IDLE;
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
        bool shouldBeVisible = showOthers && client.online && !isSelf && client.isSaveLoaded &&
                               client.sceneNum == localScene && CartSync::ShowsPlayer(client);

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
