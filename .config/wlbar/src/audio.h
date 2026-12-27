#ifndef WLBAR_AUDIO_H
#define WLBAR_AUDIO_H

#include "render.h"
#include <stdbool.h>

typedef struct AudioMon AudioMon;

AudioMon *audio_create(void);
void audio_destroy(AudioMon *a);

/* Single-threaded pw_loop FD to include directly in main poll() */
int audio_get_fd(const AudioMon *a);

/* Iterate PipeWire loop non-blocking; returns true if volume/mute changed */
bool audio_on_event(AudioMon *a);

/* Direct PipeWire volume/mute controls (0 subprocess forks!) */
bool audio_toggle_mute(AudioMon *a);
bool audio_adjust_volume(AudioMon *a, double delta); /* e.g. +0.05 or -0.05, clamped [0.0, 1.5] */

void audio_fill_snap(const AudioMon *a, BarSnap *snap);

#endif
