#include "ActorSync.h"

#include <cmath>
#include <cstring>
#include <set>
#include <unordered_map>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include "2s2h/GameInteractor/GameInteractor.h"
#include "BossSync.h"
#include "MMOnline.h"
#include "EnemyStateTable.h"
#include "NpcStateTable.h"

extern "C" {
#include "variables.h"
#include "functions.h"
#include "overlays/actors/ovl_En_St/z_en_st.h"
extern PlayState* gPlayState;
}

namespace {

// Every SkelAnime that the game has set up. An actor owns the ones that lie
// inside its instance.
std::set<uintptr_t> sSkelAnimes;

constexpr int MAX_LIMBS = 100;

// The flags that enemy actions change. The other bits belong to one machine.
constexpr u32 SYNCED_ACTOR_FLAGS = ACTOR_FLAG_ATTENTION_ENABLED | ACTOR_FLAG_HOSTILE | ACTOR_FLAG_LOCK_ON_DISABLED;

uintptr_t CodeAnchor() {
    return (uintptr_t)&Actor_Kill;
}

// The load address of the module that holds this address, or 0.
uintptr_t ModuleBase(uintptr_t address) {
#ifdef _WIN32
    HMODULE module = nullptr;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCSTR)address, &module)) {
        return 0;
    }
    return (uintptr_t)module;
#else
    Dl_info info;
    if (dladdr((void*)address, &info) == 0) {
        return 0;
    }
    return (uintptr_t)info.dli_fbase;
#endif
}

// The address of a function or a constant of the game, as a distance that is
// the same in every process of the same build. 0 means no address, or an
// address outside the game.
s64 CodeOffset(const void* pointer) {
    if (pointer == nullptr) {
        return 0;
    }
    // The module lookup is slow and the same few addresses come back every
    // frame, so the answers are kept.
    static std::unordered_map<const void*, s64> sKnown;
    auto known = sKnown.find(pointer);
    if (known != sKnown.end()) {
        return known->second;
    }

    static const uintptr_t sGameModule = ModuleBase(CodeAnchor());
    bool inGame = sGameModule != 0 && ModuleBase((uintptr_t)pointer) == sGameModule;
    s64 offset = inGame ? (s64)((uintptr_t)pointer - CodeAnchor()) : 0;
    sKnown[pointer] = offset;
    return offset;
}

template <typename T> T CodePointer(s64 offset) {
    return (offset == 0) ? nullptr : (T)(CodeAnchor() + (uintptr_t)offset);
}

constexpr char BASE64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string Encode(const void* data, size_t size) {
    const u8* bytes = (const u8*)data;
    std::string out;
    out.reserve(((size + 2) / 3) * 4);

    u32 bits = 0;
    int count = 0;
    for (size_t i = 0; i < size; i++) {
        bits = (bits << 8) | bytes[i];
        count += 8;
        while (count >= 6) {
            count -= 6;
            out += BASE64[(bits >> count) & 0x3F];
        }
    }
    if (count > 0) {
        out += BASE64[(bits << (6 - count)) & 0x3F];
    }
    return out;
}

// Returns an empty list when the text is not valid.
std::vector<u8> Decode(const nlohmann::json& value) {
    std::vector<u8> out;
    if (!value.is_string()) {
        return out;
    }

    const std::string& text = value.get_ref<const std::string&>();
    out.reserve((text.size() * 3) / 4);

    u32 bits = 0;
    int count = 0;
    for (char c : text) {
        const char* found = (c != '\0') ? strchr(BASE64, c) : nullptr;
        if (found == nullptr) {
            return {};
        }
        bits = (bits << 6) | (u32)(found - BASE64);
        count += 6;
        if (count >= 8) {
            count -= 8;
            out.push_back((u8)(bits >> count));
        }
    }
    return out;
}

std::vector<Vec3s> DecodeJoints(const nlohmann::json& value, s16 limbCount) {
    std::vector<u8> bytes = Decode(value);
    std::vector<Vec3s> joints;
    if (bytes.size() != (size_t)limbCount * sizeof(Vec3s)) {
        return joints;
    }
    joints.resize((size_t)limbCount);
    memcpy(joints.data(), bytes.data(), bytes.size());
    return joints;
}

u32 InstanceSize(Actor* actor) {
    if (actor == nullptr || actor->overlayEntry == nullptr || actor->overlayEntry->profile == nullptr) {
        return 0;
    }
    return actor->overlayEntry->profile->instanceSize;
}

// The skeletons of an actor, in the order of its instance. The order is the
// same on every client.
std::vector<SkelAnime*> SkelAnimesOf(Actor* actor) {
    std::vector<SkelAnime*> out;
    uintptr_t start = (uintptr_t)actor;
    uintptr_t end = start + InstanceSize(actor);

    for (auto it = sSkelAnimes.lower_bound(start); it != sSkelAnimes.end() && *it + sizeof(SkelAnime) <= end; ++it) {
        SkelAnime* skelAnime = (SkelAnime*)*it;
        if (skelAnime->jointTable != nullptr && skelAnime->limbCount > 0 && skelAnime->limbCount <= MAX_LIMBS) {
            out.push_back(skelAnime);
        }
    }
    return out;
}

// The memory of an actor can be used again by another actor, so the old
// skeletons must be forgotten.
void ForgetSkelAnimes(Actor* actor) {
    uintptr_t start = (uintptr_t)actor;
    uintptr_t end = start + InstanceSize(actor);
    sSkelAnimes.erase(sSkelAnimes.lower_bound(start), sSkelAnimes.lower_bound(end));
}

const EnemyStateLayout* LayoutOf(Actor* actor) {
    const EnemyStateLayout* layout = EnemyStateTable_Find(actor->id);
    return (layout != nullptr && layout->instanceSize == InstanceSize(actor)) ? layout : nullptr;
}

size_t DataSize(const EnemyStateLayout* layout) {
    size_t size = 0;
    for (u32 i = 0; i < layout->rangeCount; i++) {
        size += layout->ranges[i].size;
    }
    return size;
}

// MARK: - NPC state

const NpcStateLayout* NpcLayoutOf(Actor* actor) {
    return NpcStateTable_Find(actor->id, InstanceSize(actor));
}

constexpr s32 MAX_PATHS = 128;

// The number of a path in the list of this scene, -1 for no path, or -2 when the
// pointer is not in the list.
s32 PathIndex(const Path* path) {
    if (path == nullptr) {
        return -1;
    }
    uintptr_t start = (uintptr_t)gPlayState->setupPathList;
    uintptr_t address = (uintptr_t)path;
    if (start == 0 || address < start || (address - start) % sizeof(Path) != 0 ||
        (address - start) / sizeof(Path) >= MAX_PATHS) {
        return -2;
    }
    return (s32)((address - start) / sizeof(Path));
}

template <typename T> void Append(std::vector<u8>& data, const T& value) {
    const u8* from = (const u8*)&value;
    data.insert(data.end(), from, from + sizeof(T));
}

u32 CylinderFlags(const Collider& base) {
    return (base.atFlags & AT_ON) | ((base.acFlags & (AC_ON | AC_HARD)) << 8) | ((base.ocFlags1 & OC1_ON) << 16);
}

// Returns false when a pointer has no meaning on another machine.
bool ReadNpcState(Actor* actor, const NpcStateLayout* layout, std::vector<u8>& data) {
    for (u32 i = 0; i < layout->fieldCount; i++) {
        const NpcStateField& field = layout->fields[i];
        const u8* from = (const u8*)actor + field.offset;

        switch (field.kind) {
            case NPC_FIELD_DATA:
            case NPC_FIELD_SAME:
                data.insert(data.end(), from, from + field.size);
                break;
            case NPC_FIELD_CODE:
                for (u32 at = 0; at < field.size; at += sizeof(void*)) {
                    const void* pointer = *(void* const*)(from + at);
                    s64 offset = CodeOffset(pointer);
                    if (pointer != nullptr && offset == 0) {
                        return false;
                    }
                    Append(data, offset);
                }
                break;
            case NPC_FIELD_PATH:
                for (u32 at = 0; at < field.size; at += sizeof(void*)) {
                    s32 index = PathIndex(*(Path* const*)(from + at));
                    if (index == -2) {
                        return false;
                    }
                    Append(data, index);
                }
                break;
            case NPC_FIELD_POINTER:
                for (u32 at = 0; at < field.size; at += sizeof(void*)) {
                    Append(data, (u8)(*(void* const*)(from + at) != nullptr));
                }
                break;
            case NPC_FIELD_CYLINDER:
                for (u32 at = 0; at < field.size; at += sizeof(ColliderCylinder)) {
                    Append(data, CylinderFlags(((const ColliderCylinder*)(from + at))->base));
                }
                break;
        }
    }
    return true;
}

// Goes through the data twice: the first time it only checks, so that a state
// that does not fit leaves the NPC as it is.
bool WriteNpcState(Actor* actor, const NpcStateLayout* layout, const std::vector<u8>& data, bool write,
                   u32* failedField = nullptr) {
    size_t pos = 0;
    auto take = [&data, &pos](void* to, size_t size) {
        if (size > data.size() - pos) {
            return false;
        }
        memcpy(to, data.data() + pos, size);
        pos += size;
        return true;
    };

    for (u32 i = 0; i < layout->fieldCount; i++) {
        const NpcStateField& field = layout->fields[i];
        u8* to = (u8*)actor + field.offset;
        if (failedField != nullptr) {
            *failedField = i;
        }

        switch (field.kind) {
            case NPC_FIELD_DATA:
            case NPC_FIELD_SAME:
                if (field.size > data.size() - pos) {
                    return false;
                }
                if (field.kind == NPC_FIELD_SAME) {
                    if (memcmp(to, data.data() + pos, field.size) != 0) {
                        return false;
                    }
                } else if (write) {
                    memcpy(to, data.data() + pos, field.size);
                }
                pos += field.size;
                break;
            case NPC_FIELD_CODE:
                for (u32 at = 0; at < field.size; at += sizeof(void*)) {
                    s64 offset;
                    if (!take(&offset, sizeof(offset))) {
                        return false;
                    }
                    if (write) {
                        *(void**)(to + at) = CodePointer<void*>(offset);
                    }
                }
                break;
            case NPC_FIELD_PATH:
                for (u32 at = 0; at < field.size; at += sizeof(void*)) {
                    s32 index;
                    if (!take(&index, sizeof(index)) || index < -1 || index >= MAX_PATHS ||
                        (index >= 0 && gPlayState->setupPathList == nullptr)) {
                        return false;
                    }
                    if (write) {
                        *(Path**)(to + at) = (index < 0) ? nullptr : &gPlayState->setupPathList[index];
                    }
                }
                break;
            case NPC_FIELD_POINTER:
                for (u32 at = 0; at < field.size; at += sizeof(void*)) {
                    u8 isSet;
                    if (!take(&isSet, sizeof(isSet)) || (isSet != 0) != (*(void**)(to + at) != nullptr)) {
                        return false;
                    }
                }
                break;
            case NPC_FIELD_CYLINDER:
                for (u32 at = 0; at < field.size; at += sizeof(ColliderCylinder)) {
                    u32 flags;
                    if (!take(&flags, sizeof(flags))) {
                        return false;
                    }
                    if (write) {
                        Collider& base = ((ColliderCylinder*)(to + at))->base;
                        base.atFlags = (base.atFlags & ~AT_ON) | (flags & AT_ON);
                        base.acFlags = (base.acFlags & ~(AC_ON | AC_HARD)) | ((flags >> 8) & (AC_ON | AC_HARD));
                        base.ocFlags1 = (base.ocFlags1 & ~OC1_ON) | ((flags >> 16) & OC1_ON);
                    }
                }
                break;
        }
    }
    return pos == data.size();
}

// The update function takes the place of the action, because some NPCs have no
// action and some replace their update. The scene layer names the path list.
nlohmann::json NpcBehaviorToJson(Actor* actor, const NpcStateLayout* layout) {
    s64 update = CodeOffset((const void*)actor->update);
    s64 draw = CodeOffset((const void*)actor->draw);
    std::vector<u8> data;
    if (update == 0 || (actor->draw != nullptr && draw == 0) || !ReadNpcState(actor, layout, data)) {
        return nullptr;
    }
    return nlohmann::json::array({ update, draw, (u32)(actor->flags & SYNCED_ACTOR_FLAGS), 0,
                                   Encode(data.data(), data.size()),
                                   nlohmann::json::array({ (u32)gSaveContext.sceneLayer }) });
}

bool ApplyNpcBehavior(Actor* actor, const NpcStateLayout* layout, const ActorSync::Behavior& behavior) {
    if (behavior.actionFunc != CodeOffset((const void*)actor->update) || behavior.colliderFlags.size() != 1 ||
        behavior.colliderFlags[0] != (u32)gSaveContext.sceneLayer ||
        !WriteNpcState(actor, layout, behavior.data, false)) {
        return false;
    }
    WriteNpcState(actor, layout, behavior.data, true);
    actor->draw = CodePointer<ActorFunc>(behavior.draw);
    actor->flags = (actor->flags & ~SYNCED_ACTOR_FLAGS) | (behavior.flags & SYNCED_ACTOR_FLAGS);
    return true;
}

} // namespace

// Called by the SkelAnime init functions.
extern "C" void MMOnline_RegisterSkelAnime(SkelAnime* skelAnime) {
    sSkelAnimes.insert((uintptr_t)skelAnime);
}

namespace ActorSync {

std::string EncodeBytes(const void* data, size_t size) {
    return Encode(data, size);
}

bool DecodeBytes(const nlohmann::json& value, void* data, size_t size) {
    std::vector<u8> bytes = Decode(value);
    if (bytes.size() != size) {
        return false;
    }
    memcpy(data, bytes.data(), size);
    return true;
}

uint32_t BuildId() {
    static const uint32_t sBuildId = []() {
        uint64_t hash = 14695981039346656037ull;
        auto add = [&hash](uint64_t value) { hash = (hash ^ value) * 1099511628211ull; };
        auto addAddress = [&add](uintptr_t address) { add(address != 0 ? address - CodeAnchor() : 0); };

        for (int i = 0; i < ACTOR_ID_MAX; i++) {
            const ActorProfile* profile = gActorOverlayTable[i].profile;
            if (profile == nullptr) {
                continue;
            }
            add((uint64_t)profile->instanceSize);
            addAddress((uintptr_t)profile->init);
            addAddress((uintptr_t)profile->update);
            addAddress((uintptr_t)profile);
        }
        uint32_t id = (uint32_t)(hash ^ (hash >> 32));
        return id != 0 ? id : 1u;
    }();
    return sBuildId;
}

nlohmann::json SkeletonsToJson(Actor* actor, bool withPlayback) {
    nlohmann::json list = nlohmann::json::array();

    for (SkelAnime* skelAnime : SkelAnimesOf(actor)) {
        size_t size = (size_t)skelAnime->limbCount * sizeof(Vec3s);
        nlohmann::json item = nlohmann::json::array({ (int)skelAnime->limbCount, Encode(skelAnime->jointTable, size) });

        if (withPlayback) {
            item.push_back(CodeOffset(skelAnime->animation));
            item.push_back(CodeOffset((const void*)skelAnime->update.normal));
            item.push_back((int)skelAnime->mode);
            item.push_back(skelAnime->startFrame);
            item.push_back(skelAnime->endFrame);
            item.push_back(skelAnime->animLength);
            item.push_back(skelAnime->curFrame);
            item.push_back(skelAnime->playSpeed);
            item.push_back(skelAnime->morphWeight);
            item.push_back(skelAnime->morphRate);
            // The morph table only matters while the pose still blends.
            bool morphing = skelAnime->morphWeight != 0.0f && skelAnime->morphTable != nullptr;
            item.push_back(morphing ? Encode(skelAnime->morphTable, size) : std::string());
        }
        list.push_back(item);
    }
    return list;
}

std::vector<Skeleton> SkeletonsFromJson(const nlohmann::json& list) {
    std::vector<Skeleton> out;
    if (!list.is_array()) {
        return out;
    }

    for (const auto& item : list) {
        // A bad entry is kept as an empty one, so the next skeletons keep their
        // place in the list.
        Skeleton skeleton;
        if (item.is_array() && item.size() >= 2 && item[0].is_number_integer()) {
            int limbCount = item[0].get<int>();
            if (limbCount > 0 && limbCount <= MAX_LIMBS) {
                skeleton.limbCount = (s16)limbCount;
                skeleton.joints = DecodeJoints(item[1], skeleton.limbCount);
            }
        }

        if (!skeleton.joints.empty() && item.size() >= 13) {
            skeleton.animation = item[2].get<s64>();
            skeleton.update = item[3].get<s64>();
            skeleton.mode = (u8)item[4].get<int>();
            skeleton.startFrame = item[5].get<f32>();
            skeleton.endFrame = item[6].get<f32>();
            skeleton.animLength = item[7].get<f32>();
            skeleton.curFrame = item[8].get<f32>();
            skeleton.playSpeed = item[9].get<f32>();
            skeleton.morphWeight = item[10].get<f32>();
            skeleton.morphRate = item[11].get<f32>();
            skeleton.morph = DecodeJoints(item[12], skeleton.limbCount);

            // A morph without its table cannot go on.
            skeleton.hasPlayback = skeleton.animation != 0 && skeleton.update != 0 &&
                                   (skeleton.morphWeight == 0.0f || !skeleton.morph.empty());
        }
        out.push_back(std::move(skeleton));
    }
    return out;
}

bool ApplySkeletons(Actor* actor, const std::vector<Skeleton>& skeletons, bool playback) {
    std::vector<SkelAnime*> local = SkelAnimesOf(actor);
    if (local.empty() || local.size() != skeletons.size()) {
        return false;
    }

    bool complete = true;
    for (size_t i = 0; i < local.size(); i++) {
        SkelAnime* skelAnime = local[i];
        const Skeleton& skeleton = skeletons[i];
        if (skeleton.joints.empty() || skelAnime->limbCount != skeleton.limbCount) {
            complete = false;
            continue;
        }

        memcpy(skelAnime->jointTable, skeleton.joints.data(), skeleton.joints.size() * sizeof(Vec3s));
        // Without an animation, the next local update would read a null pointer.
        if (!playback || !skeleton.hasPlayback || skeleton.animation == 0) {
            continue;
        }

        skelAnime->animation = CodePointer<void*>(skeleton.animation);
        skelAnime->update.normal = CodePointer<s32 (*)(SkelAnime*)>(skeleton.update);
        skelAnime->mode = skeleton.mode;
        skelAnime->startFrame = skeleton.startFrame;
        skelAnime->endFrame = skeleton.endFrame;
        skelAnime->animLength = skeleton.animLength;
        skelAnime->curFrame = skeleton.curFrame;
        skelAnime->playSpeed = skeleton.playSpeed;
        skelAnime->morphWeight = skeleton.morphWeight;
        skelAnime->morphRate = skeleton.morphRate;
        if (!skeleton.morph.empty() && skelAnime->morphTable != nullptr) {
            memcpy(skelAnime->morphTable, skeleton.morph.data(), skeleton.morph.size() * sizeof(Vec3s));
        }
    }
    return complete;
}

bool HasPose(Actor* actor, const std::vector<Skeleton>& skeletons) {
    std::vector<SkelAnime*> local = SkelAnimesOf(actor);
    if (local.empty() || local.size() != skeletons.size()) {
        return false;
    }
    for (size_t i = 0; i < local.size(); i++) {
        if (skeletons[i].joints.empty() || local[i]->limbCount != skeletons[i].limbCount ||
            memcmp(local[i]->jointTable, skeletons[i].joints.data(), skeletons[i].joints.size() * sizeof(Vec3s)) != 0) {
            return false;
        }
    }
    return true;
}

nlohmann::json BehaviorToJson(Actor* actor) {
    // Just after a scene load the init of an actor waits for its object. Until then
    // the action is null, and the other clients would call it.
    if (actor->init != nullptr) {
        return nullptr;
    }

    if (actor->category == ACTORCAT_NPC) {
        const NpcStateLayout* npcLayout = NpcLayoutOf(actor);
        return npcLayout != nullptr ? NpcBehaviorToJson(actor, npcLayout) : nlohmann::json(nullptr);
    }

    const EnemyStateLayout* layout = LayoutOf(actor);
    if (layout == nullptr) {
        return nullptr;
    }

    const u8* base = (const u8*)actor;
    s64 actionFunc = CodeOffset(*(void* const*)(base + layout->actionFunc));
    if (actionFunc == 0) {
        return nullptr;
    }

    std::vector<u8> data;
    data.reserve(DataSize(layout));
    for (u32 i = 0; i < layout->rangeCount; i++) {
        const u8* from = base + layout->ranges[i].offset;
        data.insert(data.end(), from, from + layout->ranges[i].size);
    }

    nlohmann::json colliders = nlohmann::json::array();
    for (u32 i = 0; i < layout->colliderCount; i++) {
        const Collider* collider = (const Collider*)(base + layout->colliders[i]);
        colliders.push_back((int)((collider->atFlags & AT_ON) | ((collider->acFlags & (AC_ON | AC_HARD)) << 8) |
                                  ((collider->ocFlags1 & OC1_ON) << 16)));
    }

    return nlohmann::json::array({ actionFunc, CodeOffset((const void*)actor->draw),
                                   (u32)(actor->flags & SYNCED_ACTOR_FLAGS), actor->child != nullptr ? 1 : 0,
                                   Encode(data.data(), data.size()), colliders });
}

Behavior BehaviorFromJson(const nlohmann::json& value) {
    Behavior behavior;
    if (!value.is_array() || value.size() < 6 || !value[5].is_array()) {
        return behavior;
    }

    behavior.actionFunc = value[0].get<s64>();
    behavior.draw = value[1].get<s64>();
    behavior.flags = value[2].get<u32>();
    behavior.hasChild = value[3].get<int>() != 0;
    behavior.data = Decode(value[4]);
    for (const auto& flags : value[5]) {
        behavior.colliderFlags.push_back(flags.get<u32>());
    }
    behavior.valid = behavior.actionFunc != 0;
    return behavior;
}

bool ApplyBehavior(Actor* actor, const Behavior& behavior) {
    // The init would run later and start the actor again from this state.
    if (!behavior.valid || actor->init != nullptr) {
        return false;
    }

    if (actor->category == ACTORCAT_NPC) {
        const NpcStateLayout* npcLayout = NpcLayoutOf(actor);
        return npcLayout != nullptr && ApplyNpcBehavior(actor, npcLayout, behavior);
    }

    const EnemyStateLayout* layout = LayoutOf(actor);
    if (layout == nullptr || behavior.data.size() != DataSize(layout) ||
        behavior.colliderFlags.size() != layout->colliderCount) {
        return false;
    }

    // Every client runs the cutscenes of a boss with its own copy.
    if (BossSync::IsCutsceneAction(actor, CodePointer<void*>(behavior.actionFunc))) {
        return false;
    }

    // It makes its skeleton in its first update, not when it loads. Without that
    // the actions of the other one crash.
    if (actor->id == ACTOR_EN_ST && ((EnSt*)actor)->skelAnime.skeleton == nullptr) {
        return false;
    }

    // Some actions use the child actor without a check.
    if (behavior.hasChild && actor->child == nullptr) {
        if (actor->id == ACTOR_EN_WF) {
            return false;
        }
        if (actor->id == ACTOR_EN_CROW) {
            // The target of the dive attack.
            actor->child = &GET_PLAYER(gPlayState)->actor;
        }
    }

    if (!BossSync::BeforeState(actor, CodePointer<void*>(behavior.actionFunc), CodePointer<void*>(behavior.draw))) {
        return false;
    }

    u8* base = (u8*)actor;
    *(void**)(base + layout->actionFunc) = CodePointer<void*>(behavior.actionFunc);

    const u8* from = behavior.data.data();
    for (u32 i = 0; i < layout->rangeCount; i++) {
        memcpy(base + layout->ranges[i].offset, from, layout->ranges[i].size);
        from += layout->ranges[i].size;
    }

    for (u32 i = 0; i < layout->colliderCount; i++) {
        Collider* collider = (Collider*)(base + layout->colliders[i]);
        u32 flags = behavior.colliderFlags[i];
        collider->atFlags = (collider->atFlags & ~AT_ON) | (flags & AT_ON);
        collider->acFlags = (collider->acFlags & ~(AC_ON | AC_HARD)) | ((flags >> 8) & (AC_ON | AC_HARD));
        collider->ocFlags1 = (collider->ocFlags1 & ~OC1_ON) | ((flags >> 16) & OC1_ON);
    }

    actor->draw = CodePointer<ActorFunc>(behavior.draw);
    actor->flags = (actor->flags & ~SYNCED_ACTOR_FLAGS) | (behavior.flags & SYNCED_ACTOR_FLAGS);
    BossSync::AfterState(actor);
    return true;
}

void SetNpcCollision(Actor* actor) {
    const NpcStateLayout* layout = NpcLayoutOf(actor);
    if (layout == nullptr) {
        return;
    }
    for (u32 i = 0; i < layout->fieldCount; i++) {
        const NpcStateField& field = layout->fields[i];
        if (field.kind != NPC_FIELD_CYLINDER) {
            continue;
        }
        for (u32 at = 0; at < field.size; at += sizeof(ColliderCylinder)) {
            ColliderCylinder* cylinder = (ColliderCylinder*)((u8*)actor + field.offset + at);
            // A collider without an owner was never set up.
            if (cylinder->base.actor == actor && (cylinder->base.ocFlags1 & OC1_ON)) {
                Collider_UpdateCylinder(actor, cylinder);
                CollisionCheck_SetOC(gPlayState, &gPlayState->colChkCtx, &cylinder->base);
            }
        }
    }
}

const void* CurrentAction(Actor* actor) {
    const EnemyStateLayout* layout = LayoutOf(actor);
    return layout != nullptr ? *(const void**)((const u8*)actor + layout->actionFunc) : nullptr;
}

bool HasBounced(Actor* actor) {
    const EnemyStateLayout* layout = LayoutOf(actor);
    for (u32 i = 0; layout != nullptr && i < layout->colliderCount; i++) {
        if (((const Collider*)((const u8*)actor + layout->colliders[i]))->atFlags & AT_BOUNCED) {
            return true;
        }
    }
    return false;
}

bool HasPendingHit(Actor* actor) {
    const EnemyStateLayout* layout = LayoutOf(actor);
    if (layout == nullptr || layout->reportsHits) {
        return false;
    }
    for (u32 i = 0; i < layout->colliderCount; i++) {
        if (((const Collider*)((const u8*)actor + layout->colliders[i]))->acFlags & AC_HIT) {
            return true;
        }
    }
    return false;
}

bool ReportsHits(Actor* actor) {
    const EnemyStateLayout* layout = LayoutOf(actor);
    return layout != nullptr && layout->reportsHits;
}

bool HasPlayerContact(Actor* actor) {
    const EnemyStateLayout* layout = LayoutOf(actor);
    if (layout == nullptr || layout->reportsHits) {
        return false;
    }
    for (u32 i = 0; i < layout->colliderCount; i++) {
        const Collider* collider = (const Collider*)((const u8*)actor + layout->colliders[i]);
        if ((collider->atFlags & AT_HIT) || (collider->ocFlags2 & OC2_HIT_PLAYER)) {
            return true;
        }
    }
    return false;
}

bool CanTargetPuppet(Actor* actor) {
    return LayoutOf(actor) != nullptr;
}

void RegisterHooks() {
    COND_HOOK(ShouldActorInit, true, [](Actor* actor, bool* should) { ForgetSkelAnimes(actor); });
    COND_HOOK(OnActorDestroy, true, [](Actor* actor) { ForgetSkelAnimes(actor); });
}

} // namespace ActorSync
