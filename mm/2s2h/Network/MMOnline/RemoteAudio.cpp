#include "RemoteAudio.h"
#include "MMOnline.h"

#include <algorithm>
#include <cmath>

#include "audio/remote_ocarina.h"

extern "C" {
extern PlayState* gPlayState;
extern u16 gSfxParamCounts[7];
extern s16 sOcarinaSongFanfares[17];
extern s8 sOcarinaSongFanfareIoData[PLAYER_FORM_MAX];
s8 AudioSfx_ComputePanSigned(f32 x, f32 z, u8 token);
}

namespace {

constexpr size_t MAX_SFX_PER_FRAME = 16;
// Frames of the game, 20 per second.
constexpr size_t START_FRAMES = 2;
constexpr size_t MAX_WAITING_FRAMES = 5;
constexpr int MAX_HOLD_FRAMES = 4;
// The reach of an instrument, and of the sounds that the game plays at any distance.
constexpr f32 FULL_VOLUME_DISTANCE = 300.0f;
constexpr f32 SILENT_DISTANCE = 2000.0f;
// A full song replaces the music of the scene, so it starts only when it is loud
// enough to hear.
constexpr f32 MIN_SONG_VOLUME = 0.3f;

// MARK: - Recording

std::vector<MMOnlineSfxEvent> sRecorded;
bool sIsRecording = false;
u8 sNoteSerial = 0;
int sRecordedSong = -1;
u8 sRecordedSongForm = 0;

// The game names the source of a sound by the address of its position.
const Actor* FindSourceOfPlayer(PlayState* play, Player* player, const Vec3f* pos) {
    if (player->tatlActor != nullptr && pos == &player->tatlActor->projectedPos) {
        return player->tatlActor;
    }

    for (Actor* actor = play->actorCtx.actorLists[ACTORCAT_ITEMACTION].first; actor != nullptr; actor = actor->next) {
        if (pos == &actor->projectedPos) {
            bool isOfPlayer = actor->id == ACTOR_ARMS_HOOK || actor->id == ACTOR_EN_BOOM ||
                              actor->id == ACTOR_EN_ARROW || actor->id == ACTOR_EN_M_THUNDER ||
                              actor->id == ACTOR_ARROW_FIRE || actor->id == ACTOR_ARROW_ICE ||
                              actor->id == ACTOR_ARROW_LIGHT;
            return isOfPlayer ? actor : nullptr;
        }
    }

    for (Actor* actor = play->actorCtx.actorLists[ACTORCAT_EXPLOSIVES].first; actor != nullptr; actor = actor->next) {
        if (pos == &actor->projectedPos) {
            return (actor->parent == &player->actor || MMOnline_IsOwnShot(actor)) ? actor : nullptr;
        }
    }
    return nullptr;
}

// MARK: - Playback

// The sound code keeps the addresses of the position, volume and pitch while a
// sound plays, and reads them again each frame. So they live in static memory,
// not in the puppet.
struct Sound {
    u16 sfxId = 0;
    bool hasPos = false;
    Vec3f worldPos{};
    Vec3f projectedPos{};
    f32 freqScale = 1.0f;
    f32 baseVolume = 1.0f;
    f32 volume = 1.0f;
    s8 reverb = 0;
    uint32_t lastUse = 0;
};

struct Voice {
    uint32_t clientId = 0; // 0 when free
    Vec3f worldPos{};
    Vec3f projectedPos{};
    Sound sounds[MAX_SFX_PER_FRAME + 8];
    // The sounds that play only while the player asks for them every frame.
    std::vector<MMOnlineSfxEvent> loops;
    MMOnlineAudioFrame note;
    bool noteOn = false;
    int framesWithoutData = 0;
    bool waiting = true;
};

Voice sVoices[REMOTE_OCARINA_CHANNELS];
uint32_t sUseCounter = 0;
// The player whose full song plays. There is one fanfare player.
uint32_t sSongClientId = 0;

u8 ChannelOf(const Voice& voice) {
    return (u8)(&voice - sVoices);
}

void NoteOff(Voice& voice) {
    if (voice.noteOn) {
        RemoteOcarina_NoteOff(ChannelOf(voice));
        voice.noteOn = false;
    }
}

void Release(Voice& voice) {
    if (voice.clientId == 0) {
        return;
    }
    NoteOff(voice);
    AudioSfx_StopByPos(&voice.projectedPos);
    for (Sound& sound : voice.sounds) {
        if (sound.lastUse != 0 && sound.hasPos) {
            AudioSfx_StopByPos(&sound.projectedPos);
        }
        // Only the key. A sound that fades out still reads the rest.
        sound.sfxId = 0;
        sound.lastUse = 0;
    }
    voice.loops.clear();
    voice.note = MMOnlineAudioFrame{};
    voice.framesWithoutData = 0;
    voice.waiting = true;
    voice.clientId = 0;
}

Voice* FindVoice(uint32_t clientId) {
    Voice* free = nullptr;
    for (Voice& voice : sVoices) {
        if (voice.clientId == clientId) {
            return &voice;
        }
        if (voice.clientId == 0 && free == nullptr) {
            free = &voice;
        }
    }
    if (free != nullptr) {
        free->clientId = clientId;
        RemoteOcarina_Enable();
    }
    return free;
}

void Project(Vec3f& worldPos, Vec3f& projectedPos) {
    SkinMatrix_Vec3fMtxFMultXYZ(&gPlayState->viewProjectionMtxF, &worldPos, &projectedPos);
}

f32 DistanceVolume(Vec3f& worldPos) {
    f32 distance = Math_Vec3f_DistXYZ(&worldPos, &gPlayState->view.eye);
    return std::clamp((SILENT_DISTANCE - distance) / (SILENT_DISTANCE - FULL_VOLUME_DISTANCE), 0.0f, 1.0f);
}

// The game does not lower some sounds with the distance, because they always
// belong to the player at the camera.
bool IgnoresDistance(u16 sfxId) {
    return (gSfxParams[SFX_BANK(sfxId)][SFX_INDEX(sfxId)].params & SFX_FLAG_VOLUME_NO_DIST) != 0;
}

void UpdateSound(Voice& voice, Sound& sound) {
    if (sound.hasPos) {
        Project(sound.worldPos, sound.projectedPos);
    }
    sound.volume = sound.baseVolume;
    if (IgnoresDistance(sound.sfxId)) {
        sound.volume *= DistanceVolume(sound.hasPos ? sound.worldPos : voice.worldPos);
    }
}

void PlayVoiceSound(Voice& voice, const MMOnlineSfxEvent& event) {
    Sound* sound = nullptr;
    Sound* oldest = &voice.sounds[0];
    for (Sound& it : voice.sounds) {
        if (it.lastUse != 0 && it.sfxId == event.sfxId && it.hasPos == event.hasPos) {
            sound = &it;
            break;
        }
        if (it.lastUse < oldest->lastUse) {
            oldest = &it;
        }
    }
    if (sound == nullptr) {
        sound = oldest;
        if (sound->lastUse != 0 && sound->hasPos) {
            AudioSfx_StopByPos(&sound->projectedPos);
        }
    }

    sound->sfxId = event.sfxId;
    sound->hasPos = event.hasPos;
    sound->worldPos = event.pos;
    sound->freqScale = event.freqScale;
    sound->baseVolume = event.volume;
    sound->reverb = event.reverb;
    sound->lastUse = ++sUseCounter;
    UpdateSound(voice, *sound);

    if (sound->volume > 0.0f) {
        AudioSfx_PlaySfx(sound->sfxId, sound->hasPos ? &sound->projectedPos : &voice.projectedPos, 4,
                         &sound->freqScale, &sound->volume, &sound->reverb);
    }
}

bool IsLoop(u16 sfxId) {
    return (sfxId & SFX_FLAG_MASK) == 0;
}

void UpdateNoteProperties(Voice& voice) {
    f32 volume = voice.note.volume * DistanceVolume(voice.worldPos);
    s8 pan = AudioSfx_ComputePanSigned(voice.projectedPos.x, voice.projectedPos.z, 4);
    // Far instruments echo more. A close one sounds as that of the local player.
    u8 reverb = (u8)((1.0f - DistanceVolume(voice.worldPos)) * 70.0f);
    RemoteOcarina_SetProperties(ChannelOf(voice), volume, voice.note.bend, (u8)pan, reverb, voice.note.vibrato);
}

// The sequence of the full song, or -1. Saria's song has the music of a dungeon,
// which never ends, so it is not shared.
int SongSequence(int song) {
    if (song < 0 || song >= (int)ARRAY_COUNT(sOcarinaSongFanfares) || song == OCARINA_SONG_SARIAS) {
        return -1;
    }
    return (u16)sOcarinaSongFanfares[song];
}

void PlaySong(Voice& voice, const MMOnlineAudioFrame& frame) {
    int seqId = SongSequence(frame.song);
    f32 volume = DistanceVolume(voice.worldPos);
    if (seqId < 0 || frame.songForm >= PLAYER_FORM_MAX || volume < MIN_SONG_VOLUME ||
        gPlayState->csCtx.state != CS_STATE_IDLE) {
        return;
    }
    sSongClientId = voice.clientId;
    Audio_PlayRemoteFanfare((u16)seqId, (u8)sOcarinaSongFanfareIoData[frame.songForm], volume);
}

void PlayFrame(Voice& voice, const MMOnlineAudioFrame& frame) {
    if (frame.song >= 0) {
        PlaySong(voice, frame);
    }

    voice.loops.clear();
    for (const MMOnlineSfxEvent& event : frame.sfx) {
        if (IsLoop(event.sfxId)) {
            voice.loops.push_back(event);
        } else {
            PlayVoiceSound(voice, event);
        }
    }

    if (!frame.hasNote) {
        NoteOff(voice);
        voice.note = frame;
        return;
    }

    bool isNew = !voice.noteOn || frame.noteSerial != voice.note.noteSerial;
    voice.note = frame;
    if (isNew) {
        UpdateNoteProperties(voice);
        RemoteOcarina_NoteOn(ChannelOf(voice), frame.instrument, frame.pitch);
        voice.noteOn = true;
    }
}

// The packets do not arrive with an even pace. A short queue keeps the rhythm of
// the notes.
void PlayQueue(Voice& voice, std::deque<MMOnlineAudioFrame>& queue) {
    if (queue.empty()) {
        voice.waiting = true;
    } else if (voice.waiting && queue.size() < START_FRAMES && voice.framesWithoutData < MAX_HOLD_FRAMES) {
        // Wait for one more.
    } else {
        voice.waiting = false;
        voice.framesWithoutData = 0;
        do {
            PlayFrame(voice, queue.front());
            queue.pop_front();
        } while (queue.size() > MAX_WAITING_FRAMES);
        return;
    }

    // No new frame: go on with the last one, but not for long.
    if (++voice.framesWithoutData > MAX_HOLD_FRAMES) {
        voice.loops.clear();
        if (voice.framesWithoutData > 20) {
            NoteOff(voice);
        }
    }
}

bool IsFinite(const Vec3f& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

f32 ReadFloat(const nlohmann::json& value, f32 min, f32 max, f32 fallback) {
    f32 number = value.is_number() ? value.get<f32>() : fallback;
    return std::isfinite(number) ? std::clamp(number, min, max) : fallback;
}

// The sound code uses the id as an index.
bool IsPlayableSfx(int sfxId) {
    if (sfxId <= 0 || sfxId > 0x6FFF) {
        return false;
    }
    int bank = SFX_BANK(sfxId);
    return bank != BANK_SYSTEM && bank != BANK_OCARINA && SFX_INDEX(sfxId) < gSfxParamCounts[bank];
}

} // namespace

// Called by AudioSfx_PlaySfx for each sound that the game asks for.
extern "C" void MMOnline_OnSfxRequest(u16 sfxId, Vec3f* pos, f32 freqScale, f32 volume, s8 reverbAdd) {
    if (!sIsRecording) {
        return;
    }
    if (sfxId == NA_SE_OC_OCARINA) {
        sNoteSerial++;
        return;
    }
    if (pos == &gSfxDefaultPos || gPlayState == nullptr || sRecorded.size() >= MAX_SFX_PER_FRAME ||
        !IsPlayableSfx(sfxId)) {
        return;
    }

    Player* player = GET_PLAYER(gPlayState);
    if (player == nullptr) {
        return;
    }

    MMOnlineSfxEvent event;
    if (pos != &player->actor.projectedPos) {
        const Actor* source = FindSourceOfPlayer(gPlayState, player, pos);
        if (source == nullptr) {
            return;
        }
        event.hasPos = true;
        event.pos = source->world.pos;
    }
    event.sfxId = sfxId;
    event.freqScale = freqScale;
    event.volume = volume;
    event.reverb = reverbAdd;
    sRecorded.push_back(event);
}

// Called when the full song starts after the last note.
extern "C" void MMOnline_OnSongFanfare(u8 song, u8 form) {
    if (sIsRecording && SongSequence(song) >= 0) {
        sRecordedSong = song;
        sRecordedSongForm = form;
    }
}

void RemoteAudio::AddToPayload(nlohmann::json& payload) {
    if (sRecordedSong >= 0) {
        payload["song"] = { sRecordedSong, (int)sRecordedSongForm };
    }

    if (!sRecorded.empty()) {
        nlohmann::json list = nlohmann::json::array();
        for (const MMOnlineSfxEvent& event : sRecorded) {
            nlohmann::json item = { (int)event.sfxId, event.freqScale, event.volume, (int)event.reverb };
            if (event.hasPos) {
                item.push_back(event.pos.x);
                item.push_back(event.pos.y);
                item.push_back(event.pos.z);
            }
            list.push_back(std::move(item));
        }
        payload["sfx"] = std::move(list);
    }

    MMOnlineAudioFrame note;
    if (AudioOcarina_GetCurrentNote(&note.instrument, &note.pitch, &note.bend, &note.volume, &note.vibrato)) {
        payload["note"] = { (int)sNoteSerial, (int)note.instrument, (int)note.pitch,
                            (int)note.vibrato, note.bend,           note.volume };
    }
}

void RemoteAudio::ReadFromPayload(const nlohmann::json& payload, MMOnlineClientState& client) {
    MMOnlineAudioFrame frame;

    auto sfx = payload.find("sfx");
    if (sfx != payload.end() && sfx->is_array()) {
        for (const auto& item : *sfx) {
            if (frame.sfx.size() >= MAX_SFX_PER_FRAME) {
                break;
            }
            if (!item.is_array() || item.size() < 4 || !item[0].is_number_integer() ||
                !item[3].is_number_integer() || !IsPlayableSfx(item[0].get<int>())) {
                continue;
            }
            MMOnlineSfxEvent event;
            event.sfxId = (u16)item[0].get<int>();
            event.freqScale = ReadFloat(item[1], 0.0f, 4.0f, 1.0f);
            event.volume = ReadFloat(item[2], 0.0f, 1.0f, 1.0f);
            event.reverb = (s8)item[3].get<int>();
            if (item.size() >= 7) {
                constexpr f32 LIMIT = 100000.0f;
                event.hasPos = true;
                event.pos = { ReadFloat(item[4], -LIMIT, LIMIT, 0.0f), ReadFloat(item[5], -LIMIT, LIMIT, 0.0f),
                              ReadFloat(item[6], -LIMIT, LIMIT, 0.0f) };
            }
            frame.sfx.push_back(event);
        }
    }

    auto note = payload.find("note");
    if (note != payload.end() && note->is_array() && note->size() >= 6) {
        frame.hasNote = true;
        frame.noteSerial = (u8)ReadFloat((*note)[0], 0.0f, 255.0f, 0.0f);
        frame.instrument = (u8)ReadFloat((*note)[1], 0.0f, 127.0f, 0.0f);
        frame.pitch = (u8)ReadFloat((*note)[2], 0.0f, 127.0f, 0.0f);
        frame.vibrato = (u8)ReadFloat((*note)[3], 0.0f, 127.0f, 0.0f);
        frame.bend = ReadFloat((*note)[4], 0.25f, 4.0f, 1.0f);
        frame.volume = ReadFloat((*note)[5], 0.0f, 1.0f, 1.0f);
    }

    auto song = payload.find("song");
    if (song != payload.end() && song->is_array() && song->size() >= 2) {
        frame.song = (int)ReadFloat((*song)[0], -1.0f, 255.0f, -1.0f);
        frame.songForm = (u8)ReadFloat((*song)[1], 0.0f, 255.0f, 255.0f);
    }

    client.audioFrames.push_back(std::move(frame));
    // Update empties the queue. This is for a machine that stands still.
    while (client.audioFrames.size() > 40) {
        client.audioFrames.pop_front();
    }
}

void RemoteAudio::EndFrame(bool hasListeners) {
    sRecorded.clear();
    sRecordedSong = -1;
    sIsRecording = hasListeners;
}

void RemoteAudio::Update() {
    if (MMOnline::Instance == nullptr || gPlayState == nullptr) {
        StopAll();
        return;
    }

    auto& clients = MMOnline::Instance->clients;
    bool isPaused = IS_PAUSED(&gPlayState->pauseCtx);

    for (Voice& voice : sVoices) {
        auto it = clients.find(voice.clientId);
        if (voice.clientId != 0 && (it == clients.end() || it->second.puppet == nullptr || isPaused)) {
            Release(voice);
        }
    }

    for (auto& [clientId, client] : clients) {
        // RefreshPuppets made sure that the puppet is alive. Without one the
        // player is in another scene, or hidden in a cutscene.
        if (client.puppet == nullptr || isPaused || clientId == 0) {
            client.audioFrames.clear();
            continue;
        }

        Voice* voice = FindVoice(clientId);
        if (voice == nullptr) {
            client.audioFrames.clear();
            continue;
        }

        if (IsFinite(client.puppet->world.pos)) {
            voice->worldPos = client.puppet->world.pos;
        }
        Project(voice->worldPos, voice->projectedPos);
        for (Sound& sound : voice->sounds) {
            if (sound.lastUse != 0) {
                UpdateSound(*voice, sound);
            }
        }

        PlayQueue(*voice, client.audioFrames);

        for (const MMOnlineSfxEvent& event : voice->loops) {
            PlayVoiceSound(*voice, event);
        }
        if (voice->noteOn) {
            UpdateNoteProperties(*voice);
        }
        if (clientId == sSongClientId) {
            Audio_SetRemoteFanfareVolume(DistanceVolume(voice->worldPos));
        }
    }
}

void RemoteAudio::StopAll() {
    for (Voice& voice : sVoices) {
        Release(voice);
    }
}
