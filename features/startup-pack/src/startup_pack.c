#include "features/startup_pack.h"

static nt_pack_t open_pack(const char *path, uint32_t max_attempts) {
#ifdef NT_PLATFORM_WEB
    return nt_resource_open_url(path, &(nt_resource_url_options_t){.max_attempts = max_attempts, .retry_delay_ms = 500, .max_retry_delay_ms = max_attempts != 0U ? 2000U : 10000U, .idle_timeout_ms = 30000});
#else
    (void)max_attempts;
    return nt_resource_open_file(path);
#endif
}

nt_pack_t startup_pack_open(const char *path) { return open_pack(path, 10U); }
nt_pack_t startup_pack_open_optional(const char *path) { return open_pack(path, 0U); }
