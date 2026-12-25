#ifndef FEATURES_AUDIO_LIMITS_H
#define FEATURES_AUDIO_LIMITS_H

/* A game with a larger cast of sounds raises these for the whole build, up to
   the 255 slots a handle can name. */
#ifndef AUDIO_MAX_CLIPS
#define AUDIO_MAX_CLIPS 64
#endif
#ifndef AUDIO_MAX_VOICES
#define AUDIO_MAX_VOICES 32
#endif

#endif
