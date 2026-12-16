#ifndef MM_ONLINE_REMOTE_AUDIO_H
#define MM_ONLINE_REMOTE_AUDIO_H
#ifdef __cplusplus

#include <cstdint>
#include <deque>
#include <vector>

#include <nlohmann/json.hpp>

extern "C" {
#include "z64.h"
}

// The sounds of the players. A client records what its own player plays in one
// frame and sends it in PLAYER_UPDATE. The other clients play it at the puppet.

struct MMOnlineSfxEvent {
    u16 sfxId = 0;
    f32 freqScale = 1.0f;
    f32 volume = 1.0f;
    s8 reverb = 0;
    // The sound comes from something away from the player: Tatl, an arrow, the
    // hookshot tip or the Zora fins.
    bool hasPos = false;
    Vec3f pos{};
};

struct MMOnlineAudioFrame {
    std::vector<MMOnlineSfxEvent> sfx;
    // The instrument. The serial changes with each note that starts, so the same
    // note twice in a row is heard twice.
    bool hasNote = false;
    u8 noteSerial = 0;
    u8 instrument = 0;
    u8 pitch = 0;
    u8 vibrato = 0;
    f32 bend = 1.0f;
    f32 volume = 1.0f;
    // The full song that plays after the last note, or -1. The form selects the
    // instruments.
    int song = -1;
    u8 songForm = 0;
};

struct MMOnlineClientState;

namespace RemoteAudio {
// Adds the sounds of the local player since the last frame.
void AddToPayload(nlohmann::json& payload);
void ReadFromPayload(const nlohmann::json& payload, MMOnlineClientState& client);
// Ends the recording of a frame. Nothing is recorded while nobody listens.
void EndFrame(bool hasListeners);
// Plays one frame of each remote player. Call it once per game frame.
void Update();
void StopAll();
} // namespace RemoteAudio

#endif // __cplusplus
#endif // MM_ONLINE_REMOTE_AUDIO_H
