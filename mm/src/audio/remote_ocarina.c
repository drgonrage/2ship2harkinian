#include "global.h"
#include "audio/remote_ocarina.h"

void AudioScript_InitSequencePlayer(SequencePlayer* seqPlayer);
void AudioScript_InitSequenceChannel(SequenceChannel* channel);
void AudioScript_SequencePlayerSetupChannels(SequencePlayer* seqPlayer, u16 channelBits);
void AudioScript_SequenceChannelEnable(SequencePlayer* seqPlayer, u8 channelIndex, void* script);
void AudioScript_SequencePlayerProcessSequence(SequencePlayer* seqPlayer);
void AudioScript_SequencePlayerProcessSound(SequencePlayer* seqPlayer);

#define OCARINA_CHANNEL_OF_SEQ_0 13

static SequencePlayer sSeqPlayer;
static SequenceChannel sChannels[SEQ_NUM_CHANNELS];
static SfxChannelState sChannelState[REMOTE_OCARINA_CHANNELS];
// Stays false in a game without other players, and then nothing here runs.
static volatile u8 sIsWanted = false;
// The sequence that does not have the expected layout, for example from a mod.
static u8* sUnsupportedSeqData = NULL;

SequencePlayer* RemoteOcarina_GetSeqPlayer(void) {
    return sSeqPlayer.enabled ? &sSeqPlayer : NULL;
}

/**
 * Called when the audio heap is made new. The notes and layers of before are gone.
 */
void RemoteOcarina_Reset(void) {
    s32 i;

    memset(&sSeqPlayer, 0, sizeof(sSeqPlayer));
    memset(sChannels, 0, sizeof(sChannels));
    AudioScript_InitSequencePlayer(&sSeqPlayer);

    for (i = 0; i < SEQ_NUM_CHANNELS; i++) {
        sSeqPlayer.channels[i] = &sChannels[i];
        sChannels[i].seqPlayer = &sSeqPlayer;
        sChannels[i].channelIndex = i;
        AudioScript_InitSequenceChannel(&sChannels[i]);
    }
    sUnsupportedSeqData = NULL;
}

/**
 * Reads the start of sequence 0: a few settings, the start address of each
 * channel script, and then an endless delay.
 */
static s32 RemoteOcarina_ReadHeader(u8* seqData, u8** ocarinaScript, u8** idleScript, u16* tempo, u8* muteFlags) {
    u8* pc = seqData;
    u8 cmd;

    *ocarinaScript = NULL;
    while (pc < seqData + 0x80) {
        cmd = *pc;
        if ((cmd == 0xD3) || (cmd == 0xD5) || (cmd == 0xDB) || (cmd == 0xDD)) {
            if (cmd == 0xD3) {
                *muteFlags = pc[1];
            } else if (cmd == 0xDD) {
                *tempo = pc[1] * TATUMS_PER_BEAT;
            }
            pc += 2;
        } else if ((cmd == 0xD7) || ((cmd & 0xF0) == 0x90)) {
            if (cmd == (0x90 | OCARINA_CHANNEL_OF_SEQ_0)) {
                *ocarinaScript = seqData + ((pc[1] << 8) | pc[2]);
            }
            pc += 3;
        } else if (cmd == 0xFD) {
            *idleScript = pc;
            return *ocarinaScript != NULL;
        } else {
            return false;
        }
    }
    return false;
}

static void RemoteOcarina_Start(SequencePlayer* sfxPlayer) {
    u8* ocarinaScript;
    u8* idleScript;
    u16 tempo = 120 * TATUMS_PER_BEAT;
    u8 muteFlags = sfxPlayer->muteFlags;
    s32 i;

    if (sfxPlayer->seqData == sUnsupportedSeqData) {
        return;
    }
    if (!RemoteOcarina_ReadHeader(sfxPlayer->seqData, &ocarinaScript, &idleScript, &tempo, &muteFlags)) {
        sUnsupportedSeqData = sfxPlayer->seqData;
        return;
    }

    AudioScript_ResetSequencePlayer(&sSeqPlayer);
    sSeqPlayer.seqId = sfxPlayer->seqId;
    sSeqPlayer.defaultFont = sfxPlayer->defaultFont;
    // The scripts look their sound font up by it.
    sSeqPlayer.playerIndex = SEQ_PLAYER_SFX;
    sSeqPlayer.seqData = sfxPlayer->seqData;
    sSeqPlayer.tempo = tempo;
    sSeqPlayer.muteFlags = muteFlags;
    sSeqPlayer.scriptState.pc = idleScript;
    sSeqPlayer.scriptState.depth = 0;
    sSeqPlayer.finished = false;
    sSeqPlayer.enabled = true;

    AudioScript_SequencePlayerSetupChannels(&sSeqPlayer, 0xFFFF);
    for (i = 0; i < REMOTE_OCARINA_CHANNELS; i++) {
        AudioScript_SequenceChannelEnable(&sSeqPlayer, i, ocarinaScript);
        sChannels[i].sfxState = (u8*)&sChannelState[i];
    }
}

/**
 * Runs next to the sequence players of the game, and only while the sound effects run.
 */
void RemoteOcarina_Process(void) {
    SequencePlayer* sfxPlayer = &gAudioCtx.seqPlayers[SEQ_PLAYER_SFX];

    if (sSeqPlayer.enabled && (!sfxPlayer->enabled || (sfxPlayer->seqData != sSeqPlayer.seqData))) {
        AudioScript_SequencePlayerDisable(&sSeqPlayer);
    }

    if (!sSeqPlayer.enabled) {
        if (!sIsWanted || !sfxPlayer->enabled || (sfxPlayer->seqId != NA_BGM_GENERAL_SFX) ||
            (sfxPlayer->seqData == NULL)) {
            return;
        }
        RemoteOcarina_Start(sfxPlayer);
        if (!sSeqPlayer.enabled) {
            return;
        }
    }

    // The volume slider and the fades of the sound effects count here too.
    sSeqPlayer.portVolumeScale = sfxPlayer->portVolumeScale;
    sSeqPlayer.fadeVolume = sfxPlayer->fadeVolume;
    sSeqPlayer.fadeVolumeScale = sfxPlayer->fadeVolumeScale;
    sSeqPlayer.muteVolumeScale = sfxPlayer->muteVolumeScale;
    sSeqPlayer.muted = sfxPlayer->muted;

    AudioScript_SequencePlayerProcessSequence(&sSeqPlayer);
    sSeqPlayer.recalculateVolume = true;
    AudioScript_SequencePlayerProcessSound(&sSeqPlayer);
}

void RemoteOcarina_Enable(void) {
    sIsWanted = true;
}

void RemoteOcarina_NoteOn(u8 channelIndex, u8 instrumentId, u8 pitch) {
    if ((channelIndex >= REMOTE_OCARINA_CHANNELS) || (instrumentId == OCARINA_INSTRUMENT_OFF) ||
        (instrumentId > OCARINA_INSTRUMENT_AMPLIFIED_GUITAR) || (pitch > 0x3F)) {
        return;
    }

    // The same ports as AudioOcarina_PlayControllerInput and AudioSfx_PlayActiveSfx
    AUDIOCMD_CHANNEL_SET_IO(SEQ_PLAYER_REMOTE_OCARINA, channelIndex, 7, instrumentId - 1);
    AUDIOCMD_CHANNEL_SET_IO(SEQ_PLAYER_REMOTE_OCARINA, channelIndex, 5, pitch);
    AUDIOCMD_CHANNEL_SET_IO(SEQ_PLAYER_REMOTE_OCARINA, channelIndex, 0, 1);
    AUDIOCMD_CHANNEL_SET_IO(SEQ_PLAYER_REMOTE_OCARINA, channelIndex, 4, NA_SE_OC_OCARINA & 0xFF);
}

void RemoteOcarina_NoteOff(u8 channelIndex) {
    if (channelIndex < REMOTE_OCARINA_CHANNELS) {
        AUDIOCMD_CHANNEL_SET_IO(SEQ_PLAYER_REMOTE_OCARINA, channelIndex, 0, 0);
    }
}

void RemoteOcarina_SetProperties(u8 channelIndex, f32 volume, f32 freqScale, u8 pan, u8 reverb, u8 vibrato) {
    SfxChannelState* state;

    if (channelIndex >= REMOTE_OCARINA_CHANNELS) {
        return;
    }

    state = &sChannelState[channelIndex];
    state->volume = volume;
    state->freqScale = freqScale;
    state->reverb = reverb;
    state->panSigned = pan;
    state->stereoBits = 0;
    state->combFilterGain = 0;
    // No change
    state->filter = 0xFF;
    state->zVolume = 0xFF;

    AUDIOCMD_CHANNEL_SET_IO(SEQ_PLAYER_REMOTE_OCARINA, channelIndex, 2, (s8)(volume * 127.0f));
    AUDIOCMD_CHANNEL_SET_IO(SEQ_PLAYER_REMOTE_OCARINA, channelIndex, 6, vibrato & 0x7F);
}
