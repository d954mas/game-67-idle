#ifndef FEATURES_AUDIO_MIC_H
#define FEATURES_AUDIO_MIC_H

#include <stdbool.h>
#include <stdint.h>

#if defined(AUDIO_CORE_MIC_ENABLED) && AUDIO_CORE_MIC_ENABLED
#if defined(__EMSCRIPTEN__)
#error "audio-core mic.h is native only; the web build has no microphone path yet"
#endif
/* Microphone input, native only: one input device at a time, delivered as mono int16 at 48 kHz
   (the feed rate, so a voice never resamples between capture and playback). The device thread
   converts to that format and copies into a fixed lock-free ring; the game thread reads it.
   Nothing on the device thread allocates or blocks.

   The device runs only between open and close, so the OS microphone indicator is the truth:
   open when the player means to be heard (push-to-talk held, voice activation on, mic test),
   close when not. Open allocates and may take tens of milliseconds (the OS opens a stream);
   call it from the game thread, never per frame. Close keeps what was recorded readable until
   the next open, so a caller drains the tail after it.

   Needs audio_init first. All calls come from the game thread. */

#define AUDIO_MIC_RATE 48000u
#define AUDIO_MIC_FRAMES 65536u      /* ring: 1.37 s at 48 kHz, 128 KiB */
#define AUDIO_MIC_DEVICES_MAX 16u
#define AUDIO_MIC_NAME_BYTES 128u    /* UTF-8, NUL-terminated, a longer name cut between characters */
#define AUDIO_MIC_DEFAULT_DEVICE 0u  /* the system's default input at open; a switch applies at the next open */

typedef enum audio_mic_status {
    AUDIO_MIC_CLOSED = 0, /* never opened, or closed */
    AUDIO_MIC_RECORDING,
    AUDIO_MIC_NO_DEVICE,  /* no input device, or the chosen index is not in the last listing */
    AUDIO_MIC_DENIED,     /* the OS or the player refused access (Windows privacy settings) */
    AUDIO_MIC_LOST,       /* stopped by itself while open (unplugged); close, then open again */
    AUDIO_MIC_FAILED,     /* no audio (audio_init failed) or the device would not start */
} audio_mic_status_t;

typedef struct audio_mic_device {
    char name[AUDIO_MIC_NAME_BYTES];
    bool is_default;
} audio_mic_device_t;

typedef struct audio_mic_meter {
    float rms;  /* 0..1, the last device block (about 10 ms) */
    float peak; /* 0..1, the loudest sample since the previous meter call */
} audio_mic_meter_t;

/* Lists input devices into `out` (NULL: count only); returns how many exist, up to
   AUDIO_MIC_DEVICES_MAX. Entry i opens as device i + 1. Enumerates the OS each call. */
uint32_t audio_mic_devices(audio_mic_device_t *out, uint32_t capacity);
/* Starts recording from AUDIO_MIC_DEFAULT_DEVICE or entry `device` - 1 of the last listing.
   Empties the ring, the meter and the dropped count. Open while open closes first. */
audio_mic_status_t audio_mic_open(uint32_t device);
void audio_mic_close(void);
audio_mic_status_t audio_mic_status(void);
/* Recorded frames waiting to be read. */
uint32_t audio_mic_queued(void);
/* Copies up to `capacity_frames` of the oldest waiting frames; returns how many. */
uint32_t audio_mic_read(int16_t *mono, uint32_t capacity_frames);
/* Drops up to `frames` of the oldest waiting frames; returns how many. */
uint32_t audio_mic_skip(uint32_t frames);
audio_mic_meter_t audio_mic_meter(void);
/* Frames the device delivered while the ring was full, since open: the reader fell behind. */
uint32_t audio_mic_dropped(void);
/* Moves at every open that starts recording; never 0 after one. A caller that keeps the value it
   opened with knows the ring still holds its own recording while the two match. */
uint32_t audio_mic_generation(void);
#endif

#endif
