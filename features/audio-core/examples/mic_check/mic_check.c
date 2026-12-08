/* Records a few seconds from a real input device and prints what audio-core's mic.h saw:
   devices, open time, level per quarter second, frames recorded vs expected, drops.
   This opens the microphone: run it only by hand, with the person at the machine.

   mic_check [--device N] [--seconds S] [--wav out.wav] */
#include "audio_backend.h"
#include "features/audio/mic.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <time.h>
#endif

/* The backend asks for resources only through audio.c, which this tool does not link. */
uint32_t audio_core_resource_state(uint64_t asset_id) {
    (void)asset_id;
    return 0;
}
bool audio_core_resource_blob_view(uint64_t asset_id, const void **bytes, uint32_t *size) {
    (void)asset_id;
    (void)bytes;
    (void)size;
    return false;
}

static double now_ms(void) {
#if defined(_WIN32)
    LARGE_INTEGER counter, frequency;
    QueryPerformanceCounter(&counter);
    QueryPerformanceFrequency(&frequency);
    return (double)counter.QuadPart * 1000.0 / (double)frequency.QuadPart;
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1000.0 + (double)t.tv_nsec / 1e6;
#endif
}

static void sleep_ms(unsigned ms) {
#if defined(_WIN32)
    Sleep(ms);
#else
    struct timespec t = {(time_t)(ms / 1000u), (long)(ms % 1000u) * 1000000L};
    nanosleep(&t, NULL);
#endif
}

static const char *status_name(audio_mic_status_t status) {
    switch (status) {
        case AUDIO_MIC_CLOSED: return "closed";
        case AUDIO_MIC_RECORDING: return "recording";
        case AUDIO_MIC_NO_DEVICE: return "no device";
        case AUDIO_MIC_DENIED: return "denied (check Windows Settings > Privacy > Microphone)";
        case AUDIO_MIC_LOST: return "lost";
        case AUDIO_MIC_FAILED: return "failed";
    }
    return "?";
}

static float db(float linear) { return linear > 1e-6f ? 20.0f * log10f(linear) : -120.0f; }

static void put_u32(FILE *f, uint32_t v) {
    const uint8_t b[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
    fwrite(b, 1, 4, f);
}

static void put_u16(FILE *f, uint16_t v) {
    const uint8_t b[2] = {(uint8_t)v, (uint8_t)(v >> 8)};
    fwrite(b, 1, 2, f);
}

static bool write_wav(const char *path, const int16_t *pcm, uint32_t frames) {
    FILE *f = fopen(path, "wb");
    if (f == NULL) return false;
    const uint32_t bytes = frames * 2u;
    fwrite("RIFF", 1, 4, f);
    put_u32(f, 36u + bytes);
    fwrite("WAVEfmt ", 1, 8, f);
    put_u32(f, 16);
    put_u16(f, 1);
    put_u16(f, 1);
    put_u32(f, AUDIO_MIC_RATE);
    put_u32(f, AUDIO_MIC_RATE * 2u);
    put_u16(f, 2);
    put_u16(f, 16);
    fwrite("data", 1, 4, f);
    put_u32(f, bytes);
    for (uint32_t i = 0; i < frames; ++i) put_u16(f, (uint16_t)pcm[i]);
    return fclose(f) == 0;
}

int main(int argc, char **argv) {
    uint32_t device = AUDIO_MIC_DEFAULT_DEVICE;
    double seconds = 3.0;
    const char *wav = NULL;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (strcmp(argv[i], "--device") == 0) device = (uint32_t)strtoul(argv[i + 1], NULL, 10);
        else if (strcmp(argv[i], "--seconds") == 0) seconds = atof(argv[i + 1]);
        else if (strcmp(argv[i], "--wav") == 0) wav = argv[i + 1];
    }
    if (!(seconds > 0.0 && seconds <= 30.0)) seconds = 3.0;

    if (!audio_core_backend_init()) {
        printf("audio init failed: no output device or no audio backend\n");
        return 2;
    }
    audio_mic_device_t devices[AUDIO_MIC_DEVICES_MAX];
    const uint32_t count = audio_mic_devices(devices, AUDIO_MIC_DEVICES_MAX);
    printf("input devices: %u\n", (unsigned)count);
    for (uint32_t i = 0; i < count; ++i) printf("  %u%s %s\n", (unsigned)(i + 1u), devices[i].is_default ? "*" : " ", devices[i].name);

    const double open_start = now_ms();
    const audio_mic_status_t opened = audio_mic_open(device);
    printf("open device %u: %s in %.1f ms\n", (unsigned)device, status_name(opened), now_ms() - open_start);
    if (opened != AUDIO_MIC_RECORDING) {
        audio_core_backend_shutdown();
        return 1;
    }

    const uint32_t capacity = (uint32_t)(seconds * AUDIO_MIC_RATE) + AUDIO_MIC_RATE;
    int16_t *pcm = (int16_t *)calloc(capacity, sizeof(int16_t));
    uint32_t recorded = 0;
    float loudest = 0.0f;
    const double start = now_ms();
    double next_line = start + 250.0;
    printf("speak now for %.1f s\n", seconds);
    while (now_ms() - start < seconds * 1000.0) {
        sleep_ms(20);
        if (pcm != NULL) recorded += audio_mic_read(pcm + recorded, capacity - recorded);
        if (now_ms() >= next_line) {
            next_line += 250.0;
            const audio_mic_meter_t meter = audio_mic_meter();
            if (meter.peak > loudest) loudest = meter.peak;
            int bar = (int)((db(meter.rms) + 60.0f) / 2.0f);
            bar = bar < 0 ? 0 : (bar > 30 ? 30 : bar);
            printf("%5.2f s  rms %6.1f dBFS  peak %6.1f dBFS  |%.*s%*s|  %s\n", (now_ms() - start) / 1000.0, db(meter.rms), db(meter.peak), bar,
                "##############################", 30 - bar, "", status_name(audio_mic_status()));
        }
    }
    const double elapsed_s = (now_ms() - start) / 1000.0;
    audio_mic_close();
    if (pcm != NULL) recorded += audio_mic_read(pcm + recorded, capacity - recorded);

    printf("recorded %u frames in %.2f s (expected about %u), dropped %u, loudest peak %.1f dBFS\n", (unsigned)recorded, elapsed_s,
        (unsigned)(elapsed_s * AUDIO_MIC_RATE), (unsigned)audio_mic_dropped(), db(loudest));
    if (loudest < 0.001f) printf("warning: only silence came in; check the selected device and its level\n");
    if (wav != NULL && pcm != NULL) printf("wav %s: %s\n", wav, write_wav(wav, pcm, recorded) ? "written" : "failed");
    free(pcm);
    audio_core_backend_shutdown();
    return 0;
}
