#ifndef FEATURES_STEAM_PLATFORM_DISPATCH_H
#define FEATURES_STEAM_PLATFORM_DISPATCH_H
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
/* SDK extensions share the platform's one callback queue. Data lives through the handler.
   Registrations require a ready platform and are forgotten when it stops. */
typedef void (*steam_dispatch_handler)(void *context, int callback, const void *data, size_t size);
typedef void (*steam_dispatch_result)(void *context, int callback, const void *data, size_t size, bool io_failed);
bool steam_dispatch_listen(int callback, steam_dispatch_handler fn, void *context);
void steam_dispatch_unlisten(int callback, steam_dispatch_handler fn, void *context);
/* Register immediately after issuing a call, before the next platform frame. */
bool steam_dispatch_await(uint64_t call, int callback, steam_dispatch_result fn, void *context);
#ifdef __cplusplus
}
#endif
#endif
