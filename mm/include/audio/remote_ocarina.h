#ifndef AUDIO_REMOTE_OCARINA_H
#define AUDIO_REMOTE_OCARINA_H

#include "z64audio.h"

#ifdef __cplusplus
extern "C" {
#endif

// The game has a single ocarina channel, which belongs to the local player.
// This sequence player runs the ocarina script of sequence 0 on channels of its
// own, so that several remote players can play at the same time.

#define REMOTE_OCARINA_CHANNELS 7

// Takes the place of a seqPlayerIndex in the audio commands.
#define SEQ_PLAYER_REMOTE_OCARINA 0x20

// Game thread. The changes go through the audio command queue.
// Call it some time before the first note.
void RemoteOcarina_Enable(void);
void RemoteOcarina_NoteOn(u8 channelIndex, u8 instrumentId, u8 pitch);
void RemoteOcarina_NoteOff(u8 channelIndex);
// volume 0 to 1, pan 0 (left) to 127, reverb 0 to 127
void RemoteOcarina_SetProperties(u8 channelIndex, f32 volume, f32 freqScale, u8 pan, u8 reverb, u8 vibrato);

// Audio thread.
void RemoteOcarina_Reset(void);
void RemoteOcarina_Process(void);
SequencePlayer* RemoteOcarina_GetSeqPlayer(void);

#ifdef __cplusplus
}
#endif

#endif
