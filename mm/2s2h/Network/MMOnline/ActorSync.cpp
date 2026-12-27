#include "ActorSync.h"

#include <cmath>
#include <cstring>
#include <set>
#include <unordered_map>

#include <ship/Context.h>
#include <ship/resource/ResourceManager.h>
#include <spdlog/spdlog.h>

#include "2s2h/GameInteractor/GameInteractor.h"
#include "2s2h/resource/type/2shResourceType.h"
#include "BossSync.h"
#include "MMOnline.h"
#include "EnemyStateTable.h"
#include "NpcStateTable.h"
#include "SharedCodeTable.h"

extern "C" {
#include "variables.h"
#include "functions.h"
#include "overlays/actors/ovl_En_Rail_Skb/z_en_rail_skb.h"
extern PlayState* gPlayState;
int ResourceMgr_OTRSigCheck(char* imgData);
}

namespace {

// Every SkelAnime that the game has set up. An actor owns the ones that lie
// inside its instance.
std::set<uintptr_t> sSkelAnimes;

constexpr int MAX_LIMBS = 100;

// The flags that enemy actions change. The other bits belong to one machine.
constexpr u32 SYNCED_ACTOR_FLAGS = ACTOR_FLAG_ATTENTION_ENABLED | ACTOR_FLAG_HOSTILE | ACTOR_FLAG_LOCK_ON_DISABLED;

// The place of an address in SharedCodeTable.c, counted from 1. 0 means no address
// and -1 an address that is not in the list.
s64 CodeNumber(const void* pointer) {
    if (pointer == nullptr) {
        return 0;
    }

    static const std::unordered_map<const void*, s64> sNumbers = []() {
        std::unordered_map<const void*, s64> numbers;
        for (u32 i = 0; i < gSharedCodeCount; i++) {
            auto added = numbers.emplace(gSharedCode[i].address, (s64)i + 1);
            if (!added.second) {
                // The linker merged two functions with equal code (/OPT:ICF).
                SPDLOG_ERROR("[MMOnline] {} and {} have the same address", gSharedCode[i].name,
                             gSharedCode[added.first->second - 1].name);
            }
        }
        return numbers;
    }();

    auto it = sNumbers.find(pointer);
    if (it != sNumbers.end()) {
        return it->second;
    }

    static std::set<const void*> sReported;
    if (sReported.insert(pointer).second) {
        SPDLOG_WARN("[MMOnline] Not in SharedCodeTable.c: Actor_Kill + {}",
                    (s64)((uintptr_t)pointer - (uintptr_t)&Actor_Kill));
    }
    return -1;
}

const SharedCode* CodeEntry(s64 number) {
    return (number > 0 && number <= (s64)gSharedCodeCount) ? &gSharedCode[number - 1] : nullptr;
}

// Finds the address for a number from another client. Returns false for a number
// that is not in the list, or that belongs to another kind of actor.
bool FindCode(const Actor* actor, s64 number, void** pointer) {
    *pointer = nullptr;
    if (number == 0) {
        return true;
    }
    const SharedCode* entry = CodeEntry(number);
    if (entry == nullptr) {
        return false;
    }
    if (entry->group != 0) {
        const ActorProfile* profile = actor->overlayEntry != nullptr ? actor->overlayEntry->profile : nullptr;
        const SharedCode* own = profile != nullptr ? CodeEntry(CodeNumber((const void*)profile->init)) : nullptr;
        if (own == nullptr || own->group != entry->group) {
            return false;
        }
    }
    *pointer = (void*)entry->address;
    return true;
}

// An animation is the path of its asset. Empty when it is something else.
std::string AnimationPath(const void* animation) {
    return (animation != nullptr && ResourceMgr_OTRSigCheck((char*)animation)) ? std::string((const char*)animation)
                                                                               : std::string();
}

// The path of an animation that this machine has too, or null. The text stays at
// its place, because SkelAnime keeps the pointer.
const char* FindAnimation(const std::string& path, bool isPlayerAnimation) {
    constexpr size_t MAX_ANIMATIONS = 8192;
    // The type of each path that came in, 0 when there is no such asset.
    static std::unordered_map<std::string, u32> sKnown;

    auto it = sKnown.find(path);
    if (it == sKnown.end()) {
        if (!path.starts_with("__OTR__") || sKnown.size() >= MAX_ANIMATIONS) {
            return nullptr;
        }
        auto resource = Ship::Context::GetRawInstance()->GetResourceManager()->LoadResource(path);
        it = sKnown.emplace(path, resource != nullptr ? (u32)resource->GetInitData()->Type : 0).first;
    }
    u32 type = (u32)(isPlayerAnimation ? SOH::ResourceType::SOH_PlayerAnimation : SOH::ResourceType::SOH_Animation);
    return it->second == type ? it->first.c_str() : nullptr;
}

class Fingerprint {
  public:
    void Add(u64 value) {
        mHash = (mHash ^ value) * 1099511628211ull;
    }
    void Add(const char* text) {
        for (; *text != '\0'; text++) {
            Add((u64)(u8)*text);
        }
        Add((u64)0);
    }
    u32 Value() const {
        return (u32)(mHash ^ (mHash >> 32));
    }

  private:
    u64 mHash = 14695981039346656037ull;
};

// Where the AI state lies in memory. Compilers can lay out a struct in different
// ways, and then the bytes of the other client do not fit.
u32 LayoutId(const EnemyStateLayout* layout) {
    Fingerprint id;
    id.Add((u64)layout->actorId);
    id.Add((u64)layout->instanceSize);
    id.Add((u64)layout->actionFunc);
    for (u32 i = 0; i < layout->rangeCount; i++) {
        id.Add((u64)layout->ranges[i].offset);
        id.Add((u64)layout->ranges[i].size);
    }
    for (u32 i = 0; i < layout->colliderCount; i++) {
        id.Add((u64)layout->colliders[i]);
    }
    return id.Value();
}

u32 LayoutId(const NpcStateLayout* layout) {
    Fingerprint id;
    id.Add((u64)layout->actorId);
    id.Add((u64)layout->instanceSize);
    for (u32 i = 0; i < layout->fieldCount; i++) {
        id.Add((u64)layout->fields[i].kind);
        id.Add((u64)layout->fields[i].offset);
        id.Add((u64)layout->fields[i].size);
    }
    return id.Value();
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
                    s64 number = CodeNumber(pointer);
                    if (number < 0) {
                        return false;
                    }
                    Append(data, number);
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
                    s64 number;
                    void* pointer;
                    if (!take(&number, sizeof(number)) || !FindCode(actor, number, &pointer)) {
                        return false;
                    }
                    if (write) {
                        *(void**)(to + at) = pointer;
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
    s64 update = CodeNumber((const void*)actor->update);
    s64 draw = CodeNumber((const void*)actor->draw);
    std::vector<u8> data;
    if (update <= 0 || draw < 0 || !ReadNpcState(actor, layout, data)) {
        return nullptr;
    }
    return nlohmann::json::array(
        { update, draw, (u32)(actor->flags & SYNCED_ACTOR_FLAGS), 0, Encode(data.data(), data.size()),
          nlohmann::json::array({ (u32)gSaveContext.sceneLayer }), layout->instanceSize, LayoutId(layout) });
}

bool ApplyNpcBehavior(Actor* actor, const NpcStateLayout* layout, const ActorSync::Behavior& behavior) {
    void* draw;
    if (behavior.actionFunc != CodeNumber((const void*)actor->update) || !FindCode(actor, behavior.draw, &draw) ||
        behavior.layoutId != LayoutId(layout) || behavior.colliderFlags.size() != 1 ||
        behavior.colliderFlags[0] != (u32)gSaveContext.sceneLayer ||
        !WriteNpcState(actor, layout, behavior.data, false)) {
        return false;
    }
    WriteNpcState(actor, layout, behavior.data, true);
    actor->draw = (ActorFunc)draw;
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

uint32_t TableId() {
    static const uint32_t sTableId = []() {
        Fingerprint id;
        for (u32 i = 0; i < gSharedCodeCount; i++) {
            id.Add(gSharedCode[i].name);
        }
        return id.Value() != 0 ? id.Value() : 1u;
    }();
    return sTableId;
}

nlohmann::json SkeletonsToJson(Actor* actor, bool withPlayback) {
    nlohmann::json list = nlohmann::json::array();

    for (SkelAnime* skelAnime : SkelAnimesOf(actor)) {
        size_t size = (size_t)skelAnime->limbCount * sizeof(Vec3s);
        nlohmann::json item = nlohmann::json::array({ (int)skelAnime->limbCount, Encode(skelAnime->jointTable, size) });

        if (withPlayback) {
            item.push_back(AnimationPath(skelAnime->animation));
            item.push_back(CodeNumber((const void*)skelAnime->update.normal));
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
            skeleton.animation = item[2].get<std::string>();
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
            skeleton.hasPlayback = !skeleton.animation.empty() && skeleton.update > 0 &&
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
        if (!playback || !skeleton.hasPlayback) {
            continue;
        }

        const SharedCode* update = CodeEntry(skeleton.update);
        bool isPlayerAnimation = update != nullptr && strncmp(update->name, "PlayerAnimation_", 16) == 0;
        if (!isPlayerAnimation && (update == nullptr || strncmp(update->name, "SkelAnime_", 10) != 0)) {
            continue;
        }
        const char* animation = FindAnimation(skeleton.animation, isPlayerAnimation);
        if (animation == nullptr) {
            continue;
        }

        skelAnime->animation = (void*)animation;
        skelAnime->update.normal = (s32 (*)(SkelAnime*))update->address;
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
    s64 actionFunc = CodeNumber(*(void* const*)(base + layout->actionFunc));
    s64 draw = CodeNumber((const void*)actor->draw);
    if (actionFunc <= 0 || draw < 0) {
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

    return nlohmann::json::array({ actionFunc, draw, (u32)(actor->flags & SYNCED_ACTOR_FLAGS),
                                   actor->child != nullptr ? 1 : 0, Encode(data.data(), data.size()), colliders,
                                   layout->instanceSize, LayoutId(layout) });
}

// False when this actor keeps its AI state in another way on the other client.
static bool IsSameLayout(s16 actorId, u32 instanceSize, u32 layoutId) {
    const EnemyStateLayout* enemy = EnemyStateTable_Find(actorId);
    const NpcStateLayout* npc = NpcStateTable_Find(actorId, instanceSize);
    if ((enemy != nullptr && LayoutId(enemy) == layoutId) || (npc != nullptr && LayoutId(npc) == layoutId)) {
        return true;
    }

    static std::set<s16> sReported;
    if (sReported.insert(actorId).second) {
        SPDLOG_WARN(
            "[MMOnline] The AI of actor {} is not synced: its layout is different on the other client (size {})",
            actorId, instanceSize);
    }
    return false;
}

Behavior BehaviorFromJson(const nlohmann::json& value, s16 actorId) {
    Behavior behavior;
    if (!value.is_array() || value.size() < 8 || !value[5].is_array()) {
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
    behavior.layoutId = value[7].get<u32>();
    behavior.valid = behavior.actionFunc > 0 && IsSameLayout(actorId, value[6].get<u32>(), behavior.layoutId);
    return behavior;
}

bool HasSkeleton(Actor* actor) {
    return !SkelAnimesOf(actor).empty();
}

bool ApplyBehavior(Actor* actor, const Behavior& behavior, const std::vector<Skeleton>& skeletons) {
    // The init would run later and start the actor again from this state.
    if (!behavior.valid || actor->init != nullptr) {
        return false;
    }

    // Some actors (Sakon, the lady of the Bomb Shop, a Skulltula) make their skeleton in
    // their first update, not when they load. The state of a copy that has done that would
    // skip it here, and the next animation update would crash. So this one goes on by itself
    // until both have the same skeletons.
    if (SkelAnimesOf(actor).size() != skeletons.size()) {
        return false;
    }

    if (actor->category == ACTORCAT_NPC) {
        const NpcStateLayout* npcLayout = NpcLayoutOf(actor);
        return npcLayout != nullptr && ApplyNpcBehavior(actor, npcLayout, behavior);
    }

    const EnemyStateLayout* layout = LayoutOf(actor);
    if (layout == nullptr || behavior.layoutId != LayoutId(layout) || behavior.data.size() != DataSize(layout) ||
        behavior.colliderFlags.size() != layout->colliderCount) {
        return false;
    }

    void* actionFunc;
    void* draw;
    if (!FindCode(actor, behavior.actionFunc, &actionFunc) || !FindCode(actor, behavior.draw, &draw)) {
        return false;
    }

    // Every client runs the cutscenes of a boss with its own copy.
    if (BossSync::IsCutsceneAction(actor, actionFunc)) {
        return false;
    }
    if ((actor->id == ACTOR_EN_DRAGON && EnDragon_IsLocalAction(actionFunc)) ||
        (actor->id == ACTOR_EN_SNOWMAN && EnSnowman_IsLocalAction(actionFunc))) {
        return false;
    }

    // The parts of a Floormaster and of an Eeno are parent and child of each other.
    // Their actions use that without a check, so a copy without it can not take them.
    if ((actor->id == ACTOR_EN_FLOORMAS || actor->id == ACTOR_EN_SNOWMAN) && behavior.hasChild &&
        (actor->child == nullptr || actor->parent == nullptr)) {
        return false;
    }
    // A Skullfish swims around its Desbreko, and a Stalchild of Ikana goes to its grave.
    if ((actor->id == ACTOR_EN_PRZ && actor->parent == nullptr) ||
        (actor->id == ACTOR_EN_RAIL_SKB && ((EnRailSkb*)actor)->unk_22C == nullptr)) {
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

    if (!BossSync::BeforeState(actor, actionFunc, draw)) {
        return false;
    }

    u8* base = (u8*)actor;
    *(void**)(base + layout->actionFunc) = actionFunc;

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

    actor->draw = (ActorFunc)draw;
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

static ColliderElement* ElementOf(Collider* collider, int index) {
    switch (collider->shape) {
        case COLSHAPE_JNTSPH: {
            ColliderJntSph* jntSph = (ColliderJntSph*)collider;
            return (index >= 0 && index < jntSph->count && jntSph->elements != nullptr) ? &jntSph->elements[index].base
                                                                                        : nullptr;
        }
        case COLSHAPE_TRIS: {
            ColliderTris* tris = (ColliderTris*)collider;
            return (index >= 0 && index < tris->count && tris->elements != nullptr) ? &tris->elements[index].base
                                                                                    : nullptr;
        }
        case COLSHAPE_CYLINDER:
            return index == 0 ? &((ColliderCylinder*)collider)->elem : nullptr;
        case COLSHAPE_QUAD:
            return index == 0 ? &((ColliderQuad*)collider)->elem : nullptr;
        case COLSHAPE_SPHERE:
            return index == 0 ? &((ColliderSphere*)collider)->elem : nullptr;
        default:
            return nullptr;
    }
}

static int ElementCount(Collider* collider) {
    switch (collider->shape) {
        case COLSHAPE_JNTSPH:
            return ((ColliderJntSph*)collider)->count;
        case COLSHAPE_TRIS:
            return ((ColliderTris*)collider)->count;
        case COLSHAPE_CYLINDER:
        case COLSHAPE_QUAD:
        case COLSHAPE_SPHERE:
            return 1;
        default:
            return 0;
    }
}

void SetRescueCollision(Actor* actor) {
    const EnemyStateLayout* layout = LayoutOf(actor);
    for (u32 i = 0; layout != nullptr && i < layout->colliderCount; i++) {
        Collider* collider = (Collider*)((u8*)actor + layout->colliders[i]);
        // A collider without an owner was never set up. The flags come from the
        // machine that runs the enemy.
        if (collider->actor != actor || !(collider->acFlags & AC_ON)) {
            continue;
        }
        // The draw of the copy places the spheres on the skeleton. A cylinder is
        // placed by the update, which does not run.
        if (collider->shape == COLSHAPE_CYLINDER) {
            Collider_UpdateCylinder(actor, (ColliderCylinder*)collider);
        }
        CollisionCheck_SetAC(gPlayState, &gPlayState->colChkCtx, collider);
    }
}

bool TakeRescueHit(Actor* actor, RescueHit& hit) {
    const EnemyStateLayout* layout = LayoutOf(actor);
    bool found = false;
    for (u32 i = 0; layout != nullptr && i < layout->colliderCount; i++) {
        Collider* collider = (Collider*)((u8*)actor + layout->colliders[i]);
        if (collider->actor != actor || !(collider->acFlags & AC_HIT)) {
            continue;
        }
        collider->acFlags &= ~AC_HIT;
        for (int e = 0; e < ElementCount(collider); e++) {
            ColliderElement* element = ElementOf(collider, e);
            if (element == nullptr || !(element->acElemFlags & ACELEM_HIT)) {
                continue;
            }
            element->acElemFlags &= ~ACELEM_HIT;
            if (!found && element->acHitElem != nullptr) {
                hit.collider = (int)i;
                hit.element = e;
                hit.dmgFlags = element->acHitElem->atDmgInfo.dmgFlags;
                found = true;
            }
        }
    }
    if (found) {
        hit.damage = actor->colChkInfo.damage;
        hit.damageEffect = actor->colChkInfo.damageEffect;
    }
    actor->colChkInfo.damage = 0;
    return found;
}

bool PutRescueHit(Actor* actor, const RescueHit& hit, ColliderElement* from, Actor* attacker) {
    const EnemyStateLayout* layout = LayoutOf(actor);
    if (layout == nullptr || hit.collider < 0 || hit.collider >= (int)layout->colliderCount) {
        return false;
    }
    Collider* collider = (Collider*)((u8*)actor + layout->colliders[hit.collider]);
    ColliderElement* element = collider->actor == actor ? ElementOf(collider, hit.element) : nullptr;
    if (element == nullptr) {
        return false;
    }
    from->atDmgInfo.dmgFlags = hit.dmgFlags;
    element->acHitElem = from;
    element->acElemFlags |= ACELEM_HIT;
    element->acDmgInfo.hitPos.x = (s16)actor->focus.pos.x;
    element->acDmgInfo.hitPos.y = (s16)actor->focus.pos.y;
    element->acDmgInfo.hitPos.z = (s16)actor->focus.pos.z;
    collider->ac = attacker;
    collider->acFlags |= AC_HIT;
    actor->colChkInfo.damage = hit.damage;
    actor->colChkInfo.damageEffect = hit.damageEffect;
    return true;
}

bool CanTargetPuppet(Actor* actor) {
    return LayoutOf(actor) != nullptr;
}

void RegisterHooks() {
    COND_HOOK(ShouldActorInit, true, [](Actor* actor, bool* should) { ForgetSkelAnimes(actor); });
    COND_HOOK(OnActorDestroy, true, [](Actor* actor) { ForgetSkelAnimes(actor); });
}

} // namespace ActorSync
