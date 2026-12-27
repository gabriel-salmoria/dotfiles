#ifndef WLLINK_AUDIO_PW_H
#define WLLINK_AUDIO_PW_H

#include "proto.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct AudioPw AudioPw;

/* Callback invoked from PipeWire thread when a 10ms stereo Opus frame is ready for PC->Phone relay */
typedef void (*AudioRelaySendCb)(void *ud, const uint8_t *pkt, size_t len);

AudioPw *audio_pw_create(AudioRelaySendCb relay_cb, void *ud);
void audio_pw_destroy(AudioPw *a);

/* Dynamically create/destroy "Phone Mic" PipeWire Audio/Source/Virtual (0 idle overhead!) */
bool audio_pw_set_mic(AudioPw *a, bool enable);
/* Dynamically create/destroy PC->Phone sink monitor capture (0 idle overhead!) */
bool audio_pw_set_relay(AudioPw *a, bool enable);

bool audio_pw_mic_active(const AudioPw *a);
bool audio_pw_relay_active(const AudioPw *a);

/* Push incoming CH_AUDIO_UP packet from phone into the Phone Mic jitter buffer */
void audio_pw_push_mic_packet(AudioPw *a, const uint8_t *pkt, size_t len);

#endif
