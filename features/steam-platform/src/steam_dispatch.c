#include "features/steam_platform/steam_dispatch.h"
#include "steam_platform_internal.h"
bool steam_dispatch_listen(int callback, steam_dispatch_handler fn, void *context) {
    return steam_platform_internal_listen(callback, fn, context);
}
void steam_dispatch_unlisten(int callback, steam_dispatch_handler fn, void *context) {
    steam_platform_internal_unlisten(callback, fn, context);
}
bool steam_dispatch_await(uint64_t call, int callback, steam_dispatch_result fn, void *context) {
    return steam_platform_internal_await_call(call, callback, fn, context);
}
