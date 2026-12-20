#include "game_save_platform.h"

#include "game_save.h"
#include "time/nt_time.h"

#include <time.h>

#ifdef _WIN32
#include <windows.h>
#endif

int64_t game_save_platform_mono_ms(void) {
    return (int64_t)(nt_time_now() * 1000.0);
}

int64_t game_save_platform_wall_ms(void) {
#ifdef _WIN32
    FILETIME ft;
    GetSystemTimePreciseAsFileTime(&ft);
    const uint64_t ticks = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime; /* 100 ns since 1601 */
    return (int64_t)(ticks / 10000U) - 11644473600000LL;
#else
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
#endif
}

void game_save_install_web_flush(void) {}

void game_save_set_hide_listener(void (*listener)(void)) { (void)listener; }
