#include "features/startup_pack.h"

bool startup_pack_open(nt_hash32_t id, int16_t priority, const char *path) {
#ifdef NT_PLATFORM_WEB
    nt_resource_set_retry_policy(10U, 500U, 2000U);
    nt_resource_set_http_idle_timeout(30000U);
#endif
    if (nt_resource_mount(id, priority) != NT_OK) { return false; }
    if (nt_resource_load_auto(id, path) == NT_OK) { return true; }
    nt_resource_unmount(id);
    return false;
}

void startup_pack_after_present(void) {
#ifdef NT_PLATFORM_WEB
    // The engine policy is global; optional packs may start after this handoff.
    nt_resource_set_retry_policy(0U, 500U, 10000U);
    nt_resource_set_http_idle_timeout(0U);
#endif
}
