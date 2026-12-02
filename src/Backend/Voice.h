#pragma once

// Voice chat over a network play session (Backend/NetPlay.h): the microphone is encoded with Opus (16 kHz, mono, 20 ms frames, about 24 kbit/s) and travels as NetPlay's voice packets, outside the
// lockstep; what comes from the other side is decoded and played. The mode is a setting (Settings: voice_mode), changed by the game's Options screen.
//
//   VOICE_OFF   nothing is captured or played (the microphone is never opened)
//   VOICE_PUSH  the microphone is open only while the talk key is held (V, or the gamepad's right shoulder)
//   VOICE_OPEN  the microphone is open the whole session
// Voice_Attach is called when a session is adopted by the game, Voice_Detach when it ends; the session's NetPlay_Poll does the rest.

#include <stdbool.h>
#include "NetPlay.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { VOICE_OFF, VOICE_PUSH, VOICE_OPEN, VOICE_MODE_COUNT } VoiceMode;

void Voice_SetMode(VoiceMode mode);
VoiceMode Voice_GetMode(void);
void Voice_SetVolume(int percent); // what comes from the other side (0 to 100)
void Voice_Attach(NetPlay *n);
void Voice_Detach(void);
bool Voice_Talking(void);    // the microphone is open and sending now
bool Voice_Hearing(void);    // the other side was heard within the last half second

// The talk key's state (SDL2/Input.c)
bool Input_TalkHeld(void);

#ifdef __cplusplus
}
#endif
