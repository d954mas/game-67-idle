#include "features/platform_sdk/platform_sdk_web.h"

#include "features/platform_sdk/platform_sdk.h"
#include "features/platform_sdk/platform_sdk_cloud.h"

#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#endif

#if defined(__EMSCRIPTEN__)

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void platform_sdk_web_complete_interstitial(unsigned int request_id, int supported, int shown, int reason);
void platform_sdk_web_complete_rewarded(unsigned int request_id, int supported, int shown, int rewarded, int reason);
void platform_sdk_web_complete_init(int ready);
void platform_sdk_web_complete_login(int supported, int authorized, int reason, char *name, char *avatar_url);
void platform_sdk_web_set_player(int authorized, char *name, char *avatar_url);
void platform_sdk_web_portal_pause(void);
void platform_sdk_web_ad_visible(unsigned int request_id, int visible);
void platform_sdk_web_portal_resume(void);
void platform_sdk_web_portal_audio(int enabled);
void platform_sdk_web_portal_sound(int sound, int muted);
void platform_sdk_web_complete_leaderboard_submit(char *board_id, int scope, int status);
uint32_t platform_sdk_web_leaderboard_generation(void);
void platform_sdk_web_leaderboard_begin(void);
void platform_sdk_web_leaderboard_row(int around, double value, int rank, int you,
                                      char *name, char *avatar_url, char *extra);
void platform_sdk_web_complete_leaderboard_fetch(char *board_id, int scope, int status,
                                                 int has_player, int player_rank, double player_value);

typedef void (*platform_sdk_web_fn)(void);

/* clang-format off */
EM_JS_DEPS(platform_sdk_web_backend, "$UTF8ToString,$stringToNewUTF8,$getWasmTableEntry")

/* The selected adapter is a plain ES module and cannot reach the wasm exports,
   so the pause path is published as two globals the moment the backend is
   installed. */
EM_JS(void, platform_sdk_web_install_portal_hooks, (void), {
    globalThis.__platformSdkPortalPause = function () {
        _platform_sdk_web_portal_pause();
    };
    globalThis.__platformSdkAdVisible = function (requestId, visible) {
        _platform_sdk_web_ad_visible(requestId >>> 0, visible ? 1 : 0);
    };
    globalThis.__platformSdkPortalResume = function () {
        _platform_sdk_web_portal_resume();
    };
    globalThis.__platformSdkPortalAudio = function (enabled) {
        _platform_sdk_web_portal_audio(enabled ? 1 : 0);
    };
    globalThis.__platformSdkPortalSound = function (sound, muted) {
        _platform_sdk_web_portal_sound(sound | 0, muted ? 1 : 0);
    };
    var lifecycle = globalThis.__platformSdkLifecycleState;
    if (lifecycle && typeof lifecycle === "object") {
        _platform_sdk_web_portal_audio(lifecycle.audioEnabled === false ? 0 : 1);
        var sounds = Array.isArray(lifecycle.soundMuted) ? lifecycle.soundMuted : [];
        for (var sound = 0; sound < sounds.length; sound++) {
            _platform_sdk_web_portal_sound(sound, sounds[sound] ? 1 : 0);
        }
        if (lifecycle.paused) {
            _platform_sdk_web_portal_pause();
        }
    }
})

EM_JS(char *, platform_sdk_web_backend_locale, (void), {
    var backend = globalThis.__platformSdkInternalBackend;
    if (!backend || typeof backend.getLocale !== "function") return 0;
    var tag = backend.getLocale();
    if (!tag) return 0;
    return stringToNewUTF8(String(tag));
})

EM_JS(int, platform_sdk_web_backend_init, (void), {
    var backend = globalThis.__platformSdkInternalBackend;
    if (!backend || typeof backend.ready !== "function") {
        _platform_sdk_web_complete_init(0);
        return 0;
    }
    Promise.resolve(backend.ready()).then(function (ready) {
        _platform_sdk_web_complete_init(ready ? 1 : 0);
        var web = globalThis.__platformSdkWeb;
        if (ready && web && web.readPlayer) web.readPlayer();
    });
    return 0;
})

EM_JS(void, platform_sdk_web_backend_game_loading_progress, (double progress01), {
    var progress = Math.max(0, Math.min(1, Number(progress01) || 0));
    if (typeof globalThis.__platformSdkSetLoadingProgress === "function") {
        globalThis.__platformSdkSetLoadingProgress(progress);
    }
    var backend = globalThis.__platformSdkInternalBackend;
    if (!backend || typeof backend.gameLoadingProgress !== "function") return;
    backend.gameLoadingProgress(progress);
})

EM_JS(void, platform_sdk_web_backend_game_loading_finished, (void), {
    var backend = globalThis.__platformSdkInternalBackend;
    if (!backend || typeof backend.gameLoadingFinished !== "function") return;
    Promise.resolve(backend.gameLoadingFinished());
})

EM_JS(void, platform_sdk_web_backend_hide_loading_screen, (void), {
    if (typeof globalThis.__platformSdkHideLoadingOverlay === "function") {
        globalThis.__platformSdkHideLoadingOverlay();
    }
})

EM_JS(void, platform_sdk_web_backend_show_banner, (void), {
    var backend = globalThis.__platformSdkInternalBackend;
    if (!backend || typeof backend.showBanner !== "function") return;
    Promise.resolve(backend.showBanner());
})

EM_JS(void, platform_sdk_web_backend_hide_banner, (void), {
    var backend = globalThis.__platformSdkInternalBackend;
    if (!backend || typeof backend.hideBanner !== "function") return;
    Promise.resolve(backend.hideBanner());
})

EM_JS(int, platform_sdk_web_backend_sound_switches, (void), {
    var backend = globalThis.__platformSdkInternalBackend;
    if (!backend || typeof backend.soundSwitches !== "function") return 0;
    return backend.soundSwitches() ? 1 : 0;
})

EM_JS(void, platform_sdk_web_backend_set_sound_muted, (int sound, int muted), {
    var backend = globalThis.__platformSdkInternalBackend;
    if (!backend || typeof backend.setSoundMuted !== "function") return;
    backend.setSoundMuted(sound, muted !== 0);
})

EM_JS(void, platform_sdk_web_backend_game_ready, (void), {
    var backend = globalThis.__platformSdkInternalBackend;
    if (!backend || typeof backend.gameReady !== "function") return;
    Promise.resolve(backend.gameReady());
})

EM_JS(void, platform_sdk_web_backend_gameplay_start, (void), {
    var backend = globalThis.__platformSdkInternalBackend;
    if (!backend || typeof backend.gameplayStart !== "function") return;
    Promise.resolve(backend.gameplayStart());
})

EM_JS(void, platform_sdk_web_backend_gameplay_stop, (void), {
    var backend = globalThis.__platformSdkInternalBackend;
    if (!backend || typeof backend.gameplayStop !== "function") return;
    Promise.resolve(backend.gameplayStop());
})

EM_JS(void, platform_sdk_web_backend_measure,
      (const char *category_ptr, const char *what_ptr, const char *action_ptr), {
    var backend = globalThis.__platformSdkInternalBackend;
    if (!backend || typeof backend.measure !== "function") return;
    var category = category_ptr ? UTF8ToString(category_ptr) : "";
    var what = what_ptr ? UTF8ToString(what_ptr) : "";
    var action = action_ptr ? UTF8ToString(action_ptr) : "";
    Promise.resolve(backend.measure(category, what, action));
})

EM_JS(int, platform_sdk_web_backend_show_interstitial, (const char *placement_ptr, unsigned int request_id), {
    function reasonCode(reason, shown) {
        if (reason === "unsupported") return 1;
        if (reason === "not_ready") return 2;
        if (reason === "rate_limited") return 3;
        if (reason === "failed") return 4;
        if (reason === "skipped") return 5;
        if (reason === "declined") return 6;
        if (reason === "completed" || shown) return 7;
        if (reason === "timeout") return 8;
        return 4;
    }

    var backend = globalThis.__platformSdkInternalBackend;
    if (!backend || typeof backend.showInterstitial !== "function") return 0;
    var placement = placement_ptr ? UTF8ToString(placement_ptr) : "";
    Promise.resolve(backend.showInterstitial(placement, request_id)).then(function (result) {
        result = result || {};
        globalThis.__platformSdkWeb.completeInterstitial(
            request_id, result.supported ? 1 : 0,
            result.shown ? 1 : 0,
            reasonCode(result.reason, result.shown));
    });
    return 1;
})

EM_JS(int, platform_sdk_web_backend_show_rewarded, (const char *placement_ptr, unsigned int request_id), {
    function reasonCode(reason, rewarded, shown) {
        if (reason === "unsupported") return 1;
        if (reason === "not_ready") return 2;
        if (reason === "rate_limited") return 3;
        if (reason === "failed") return 4;
        if (reason === "skipped") return 5;
        if (reason === "declined") return 6;
        if (reason === "completed" || rewarded) return 7;
        if (shown) return 5;
        if (reason === "timeout") return 8;
        return 4;
    }

    var backend = globalThis.__platformSdkInternalBackend;
    if (!backend || typeof backend.showRewarded !== "function") return 0;
    var placement = placement_ptr ? UTF8ToString(placement_ptr) : "";
    Promise.resolve(backend.showRewarded(placement, request_id)).then(function (result) {
        result = result || {};
        _platform_sdk_web_complete_rewarded(
            request_id, result.supported ? 1 : 0,
            result.shown ? 1 : 0,
            result.rewarded ? 1 : 0,
            reasonCode(result.reason, result.rewarded, result.shown));
    });
    return 1;
})

EM_JS(int, platform_sdk_web_backend_login, (void), {
    function reasonCode(reason) {
        if (reason === "unsupported") return 1;
        if (reason === "not_ready") return 2;
        if (reason === "failed") return 3;
        if (reason === "declined") return 4;
        if (reason === "accepted") return 5;
        return 3;
    }

    var backend = globalThis.__platformSdkInternalBackend;
    if (!backend || typeof backend.login !== "function") return 0;
    Promise.resolve(backend.login()).then(function (result) {
        result = result || {};
        globalThis.__platformSdkWeb.completeLogin(
            result.supported ? 1 : 0,
            result.authorized ? 1 : 0,
            reasonCode(result.reason),
            stringToNewUTF8(String(result.name || "")),
            stringToNewUTF8(String(result.avatarUrl || "")));
    });
    return 1;
})

/* Adapter answers speak the leaderboard status vocabulary. */
EM_JS(int, platform_sdk_web_backend_leaderboard_caps, (const char *board_id_ptr), {
    var backend = globalThis.__platformSdkInternalBackend;
    if (!backend || typeof backend.leaderboardCaps !== "function") return 0;
    var boardId = board_id_ptr ? UTF8ToString(board_id_ptr) : "";
    var caps = backend.leaderboardCaps(boardId) || {};
    return (caps.canRead ? 1 : 0) | (caps.canWrite ? 2 : 0) |
           (caps.needsLogin ? 4 : 0) | (caps.nativePopup ? 8 : 0);
})

EM_JS(int, platform_sdk_web_backend_leaderboard_submit,
      (const char *board_id_ptr, int scope, double value, const char *extra_ptr), {
    function statusCode(status) {
        if (status === "ok") return 0;
        if (status === "unsupported") return 1;
        if (status === "needs_login") return 2;
        if (status === "rate_limited") return 3;
        return 4;
    }

    var backend = globalThis.__platformSdkInternalBackend;
    if (!backend || typeof backend.submitScore !== "function") return 0;
    var generation = globalThis.__platformSdkWeb.leaderboardGeneration();
    var boardId = board_id_ptr ? UTF8ToString(board_id_ptr) : "";
    var extra = extra_ptr ? UTF8ToString(extra_ptr) : "";
    function settle(status) {
        if (generation !== globalThis.__platformSdkWeb.leaderboardGeneration()) return;
        globalThis.__platformSdkWeb.completeLeaderboardSubmit(stringToNewUTF8(boardId), scope, status);
    }
    Promise.resolve(backend.submitScore(boardId, scope, value, extra)).then(function (result) {
        settle(statusCode((result || {}).status));
    });
    return 1;
})

EM_JS(int, platform_sdk_web_backend_leaderboard_fetch, (const char *board_id_ptr, int scope), {
    function statusCode(status) {
        if (status === "ok") return 0;
        if (status === "unsupported") return 1;
        if (status === "needs_login") return 2;
        if (status === "rate_limited") return 3;
        return 4;
    }
    function pushRows(rows, around) {
        if (!Array.isArray(rows)) return;
        for (var i = 0; i < rows.length; i++) {
            var row = rows[i] || {};
            globalThis.__platformSdkWeb.leaderboardRow(
                around ? 1 : 0,
                Number(row.value) || 0,
                Number(row.rank) | 0,
                row.you ? 1 : 0,
                stringToNewUTF8(String(row.name || "")),
                stringToNewUTF8(String(row.avatarUrl || "")),
                stringToNewUTF8(typeof row.extra === "string" ? row.extra : ""));
        }
    }

    var backend = globalThis.__platformSdkInternalBackend;
    if (!backend || typeof backend.fetchEntries !== "function") return 0;
    var generation = globalThis.__platformSdkWeb.leaderboardGeneration();
    var boardId = board_id_ptr ? UTF8ToString(board_id_ptr) : "";
    /* Rows are staged and settled inside one synchronous handler, so two
       boards answering in the same tick cannot interleave their rows. */
    function settle(status, page) {
        if (generation !== globalThis.__platformSdkWeb.leaderboardGeneration()) return;
        page = page || {};
        var player = page.player || null;
        globalThis.__platformSdkWeb.leaderboardBegin();
        if (status === 0) {
            pushRows(page.top, false);
            pushRows(page.around, true);
        }
        globalThis.__platformSdkWeb.completeLeaderboardFetch(
            stringToNewUTF8(boardId), scope, status,
            player ? 1 : 0,
            player ? (Number(player.rank) | 0) : 0,
            player ? (Number(player.value) || 0) : 0);
    }
    Promise.resolve(backend.fetchEntries(boardId, scope)).then(function (result) {
        result = result || {};
        settle(statusCode(result.status), result);
    });
    return 1;
})

EM_JS(int, platform_sdk_web_backend_leaderboard_open, (const char *board_id_ptr), {
    var backend = globalThis.__platformSdkInternalBackend;
    if (!backend || typeof backend.showLeaderboard !== "function") return 0;
    var boardId = board_id_ptr ? UTF8ToString(board_id_ptr) : "";
    Promise.resolve(backend.showLeaderboard(boardId));
    return 1;
})

EM_JS(void, platform_sdk_web_backend_destroy, (void), {
    var backend = globalThis.__platformSdkInternalBackend;
    if (!backend || typeof backend.destroy !== "function") return;
    backend.destroy();
})

/* The optional parts' completions reach the page as function-table entries,
   not exports: a game that installs none of a part links none of its code. */
EM_JS(void, platform_sdk_web_bind_social,
      (platform_sdk_web_fn login, platform_sdk_web_fn player, platform_sdk_web_fn generation,
       platform_sdk_web_fn begin, platform_sdk_web_fn row, platform_sdk_web_fn submit, platform_sdk_web_fn fetch), {
    var web = globalThis.__platformSdkWeb || (globalThis.__platformSdkWeb = {});
    web.completeLogin = getWasmTableEntry(login);
    web.setPlayer = getWasmTableEntry(player);
    web.leaderboardGeneration = getWasmTableEntry(generation);
    web.leaderboardBegin = getWasmTableEntry(begin);
    web.leaderboardRow = getWasmTableEntry(row);
    web.completeLeaderboardSubmit = getWasmTableEntry(submit);
    web.completeLeaderboardFetch = getWasmTableEntry(fetch);
    /* A player already signed in to the portal is known the moment the SDK
       answers, so no screen has to ask. */
    web.readPlayer = function () {
        var backend = globalThis.__platformSdkInternalBackend;
        if (!backend || typeof backend.getPlayer !== "function") return;
        Promise.resolve(backend.getPlayer()).then(function (player) {
            player = player || {};
            web.setPlayer(
                player.authorized ? 1 : 0,
                stringToNewUTF8(String(player.name || "")),
                stringToNewUTF8(String(player.avatarUrl || "")));
        });
    };
})

EM_JS(void, platform_sdk_web_bind_interstitial, (platform_sdk_web_fn complete), {
    var web = globalThis.__platformSdkWeb || (globalThis.__platformSdkWeb = {});
    web.completeInterstitial = getWasmTableEntry(complete);
})
/* clang-format on */

static platform_sdk_ad_reason_t reason_from_int(int reason) {
    if (reason < PLATFORM_SDK_AD_REASON_NONE || reason > PLATFORM_SDK_AD_REASON_TIMEOUT) {
        return PLATFORM_SDK_AD_REASON_FAILED;
    }
    return (platform_sdk_ad_reason_t)reason;
}

void platform_sdk_web_complete_interstitial(unsigned int request_id, int supported, int shown, int reason) {
    platform_sdk_backend_complete_interstitial_request(request_id, (platform_sdk_ad_result_t){
        .supported = supported != 0,
        .shown = shown != 0,
        .reason = reason_from_int(reason),
    });
}

EMSCRIPTEN_KEEPALIVE
void platform_sdk_web_complete_rewarded(unsigned int request_id, int supported, int shown, int rewarded, int reason) {
    platform_sdk_backend_complete_rewarded_request(request_id, (platform_sdk_rewarded_result_t){
        .supported = supported != 0,
        .shown = shown != 0,
        .rewarded = rewarded != 0,
        .reason = reason_from_int(reason),
    });
}

EMSCRIPTEN_KEEPALIVE
void platform_sdk_web_complete_init(int ready) {
    platform_sdk_backend_complete_init(ready != 0);
}

static platform_sdk_auth_reason_t auth_reason_from_int(int reason) {
    if (reason < PLATFORM_SDK_AUTH_REASON_NONE || reason > PLATFORM_SDK_AUTH_REASON_ACCEPTED) {
        return PLATFORM_SDK_AUTH_REASON_FAILED;
    }
    return (platform_sdk_auth_reason_t)reason;
}

/* The strings are minted on the JS side for this call alone. */
void platform_sdk_web_complete_login(int supported, int authorized, int reason, char *name, char *avatar_url) {
    platform_sdk_backend_complete_login((platform_sdk_auth_result_t){
        .supported = supported != 0,
        .authorized = authorized != 0,
        .reason = auth_reason_from_int(reason),
        .name = name,
        .avatar_url = avatar_url,
    });
    free(name);
    free(avatar_url);
}

void platform_sdk_web_set_player(int authorized, char *name, char *avatar_url) {
    platform_sdk_backend_set_player(authorized != 0, name, avatar_url);
    free(name);
    free(avatar_url);
}


static platform_sdk_leaderboard_status_t leaderboard_status_from_int(int status) {
    if (status < PLATFORM_SDK_LEADERBOARD_OK || status > PLATFORM_SDK_LEADERBOARD_FAILED) {
        return PLATFORM_SDK_LEADERBOARD_FAILED;
    }
    return (platform_sdk_leaderboard_status_t)status;
}

static uint32_t leaderboard_value_from_double(double value) {
    if (!(value > 0.0)) return 0u;
    if (value >= 4294967295.0) return 4294967295u;
    return (uint32_t)value;
}

uint32_t platform_sdk_web_leaderboard_generation(void) {
    return platform_sdk_backend_leaderboard_generation();
}

void platform_sdk_web_complete_leaderboard_submit(char *board_id, int scope, int status) {
    platform_sdk_backend_complete_leaderboard_submit(board_id, scope, leaderboard_status_from_int(status));
    free(board_id);
}

/* One page of rows staged by the fetch handler before it settles. Fixed
   buffers: a longer name is cut, a longer URL or payload is dropped, because
   a cut URL is not an image and a cut payload is not a record. */
#define WEB_LB_NAME_MAX 96
#define WEB_LB_URL_MAX 256
#define WEB_LB_EXTRA_MAX 128
#define WEB_LB_ROWS_MAX (PLATFORM_SDK_LEADERBOARD_TOP_MAX + PLATFORM_SDK_LEADERBOARD_AROUND_MAX)

typedef struct web_lb_row_t {
    char name[WEB_LB_NAME_MAX];
    char avatar_url[WEB_LB_URL_MAX];
    char extra[WEB_LB_EXTRA_MAX];
} web_lb_row_t;

static struct {
    platform_sdk_leaderboard_entry_t top[PLATFORM_SDK_LEADERBOARD_TOP_MAX];
    platform_sdk_leaderboard_entry_t around[PLATFORM_SDK_LEADERBOARD_AROUND_MAX];
    web_lb_row_t strings[WEB_LB_ROWS_MAX];
    int top_count;
    int around_count;
} g_web_lb_page;

void platform_sdk_web_leaderboard_begin(void) {
    g_web_lb_page.top_count = 0;
    g_web_lb_page.around_count = 0;
}

static void copy_or_drop(char *dst, size_t cap, const char *src) {
    if (src != NULL && strlen(src) < cap) {
        memcpy(dst, src, strlen(src) + 1u);
    } else {
        dst[0] = '\0';
    }
}

void platform_sdk_web_leaderboard_row(int around, double value, int rank, int you,
                                      char *name, char *avatar_url, char *extra) {
    platform_sdk_leaderboard_entry_t *entry = NULL;
    if (around) {
        if (g_web_lb_page.around_count < PLATFORM_SDK_LEADERBOARD_AROUND_MAX) {
            entry = &g_web_lb_page.around[g_web_lb_page.around_count++];
        }
    } else if (g_web_lb_page.top_count < PLATFORM_SDK_LEADERBOARD_TOP_MAX) {
        entry = &g_web_lb_page.top[g_web_lb_page.top_count++];
    }
    if (entry != NULL) {
        web_lb_row_t *strings = &g_web_lb_page.strings[
            around ? PLATFORM_SDK_LEADERBOARD_TOP_MAX + g_web_lb_page.around_count - 1
                   : g_web_lb_page.top_count - 1];
        (void)snprintf(strings->name, sizeof(strings->name), "%s", name != NULL ? name : "");
        copy_or_drop(strings->avatar_url, sizeof(strings->avatar_url), avatar_url);
        copy_or_drop(strings->extra, sizeof(strings->extra), extra);
        entry->value = leaderboard_value_from_double(value);
        entry->rank = rank > 0 ? rank : 0;
        entry->you = you != 0;
        entry->name = strings->name;
        entry->avatar_url = strings->avatar_url;
        entry->extra = strings->extra;
    }
    free(name);
    free(avatar_url);
    free(extra);
}

void platform_sdk_web_complete_leaderboard_fetch(char *board_id, int scope, int status,
                                                 int has_player, int player_rank, double player_value) {
    const platform_sdk_leaderboard_page_t page = {
        .top = g_web_lb_page.top,
        .top_count = g_web_lb_page.top_count,
        .around = g_web_lb_page.around_count > 0 ? g_web_lb_page.around : NULL,
        .around_count = g_web_lb_page.around_count,
        .has_player = has_player != 0,
        .player_rank = player_rank > 0 ? player_rank : 0,
        .player_value = leaderboard_value_from_double(player_value),
    };
    platform_sdk_backend_complete_leaderboard_fetch(board_id, scope, leaderboard_status_from_int(status), &page);
    platform_sdk_web_leaderboard_begin();
    free(board_id);
}

EMSCRIPTEN_KEEPALIVE
void platform_sdk_web_ad_visible(unsigned int request_id, int visible) {
    platform_sdk_backend_ad_visible(request_id, visible != 0);
}

EMSCRIPTEN_KEEPALIVE
void platform_sdk_web_portal_pause(void) {
    platform_sdk_backend_portal_pause();
}

EMSCRIPTEN_KEEPALIVE
void platform_sdk_web_portal_resume(void) {
    platform_sdk_backend_portal_resume();
}

EMSCRIPTEN_KEEPALIVE
void platform_sdk_web_portal_audio(int enabled) {
    platform_sdk_backend_portal_audio(enabled != 0);
}

EMSCRIPTEN_KEEPALIVE
void platform_sdk_web_portal_sound(int sound, int muted) {
    platform_sdk_backend_portal_sound((platform_sdk_sound_t)sound, muted != 0);
}

static bool web_backend_locale(char *out, size_t out_size, void *userdata) {
    (void)userdata;
    if (out == NULL || out_size == 0u) return false;
    out[0] = '\0';

    char *tag = platform_sdk_web_backend_locale();
    if (tag == NULL) return false;
    (void)snprintf(out, out_size, "%s", tag);
    free(tag);
    return out[0] != '\0';
}

static bool web_backend_init(void *userdata) {
    (void)userdata;
    return platform_sdk_web_backend_init() != 0;
}

static void web_backend_game_loading_progress(float progress01, void *userdata) {
    (void)userdata;
    platform_sdk_web_backend_game_loading_progress((double)progress01);
}

static void web_backend_hide_loading_screen(void *userdata) {
    (void)userdata;
    platform_sdk_web_backend_hide_loading_screen();
}

static void web_backend_game_loading_finished(void *userdata) {
    (void)userdata;
    platform_sdk_web_backend_game_loading_finished();
}

static void web_backend_game_ready(void *userdata) {
    (void)userdata;
    platform_sdk_web_backend_game_ready();
}

static void web_backend_gameplay_start(void *userdata) {
    (void)userdata;
    platform_sdk_web_backend_gameplay_start();
}

static void web_backend_gameplay_stop(void *userdata) {
    (void)userdata;
    platform_sdk_web_backend_gameplay_stop();
}

static void web_backend_show_banner(void *userdata) {
    (void)userdata;
    platform_sdk_web_backend_show_banner();
}

static void web_backend_hide_banner(void *userdata) {
    (void)userdata;
    platform_sdk_web_backend_hide_banner();
}

static bool web_backend_sound_switches(void *userdata) {
    (void)userdata;
    return platform_sdk_web_backend_sound_switches() != 0;
}

static void web_backend_set_sound_muted(platform_sdk_sound_t sound, bool muted, void *userdata) {
    (void)userdata;
    platform_sdk_web_backend_set_sound_muted((int)sound, muted ? 1 : 0);
}

static void web_backend_measure(const char *category, const char *what,
                                const char *action, void *userdata) {
    (void)userdata;
    platform_sdk_web_backend_measure(category, what, action);
}

static platform_sdk_result_t web_backend_show_interstitial(const char *placement, void *userdata) {
    (void)userdata;
    return platform_sdk_web_backend_show_interstitial(
        placement, platform_sdk_active_interstitial_request_id()) != 0
        ? PLATFORM_SDK_RESULT_OK
        : PLATFORM_SDK_RESULT_NOT_READY;
}

static platform_sdk_result_t web_backend_show_rewarded(const char *placement, void *userdata) {
    (void)userdata;
    return platform_sdk_web_backend_show_rewarded(
        placement, platform_sdk_active_rewarded_request_id()) != 0
        ? PLATFORM_SDK_RESULT_OK
        : PLATFORM_SDK_RESULT_NOT_READY;
}

static platform_sdk_result_t web_backend_login(void *userdata) {
    (void)userdata;
    return platform_sdk_web_backend_login() != 0
        ? PLATFORM_SDK_RESULT_OK
        : PLATFORM_SDK_RESULT_UNSUPPORTED;
}

static platform_sdk_leaderboard_caps_t web_backend_leaderboard_caps(const char *board_id, void *userdata) {
    (void)userdata;
    const int bits = platform_sdk_web_backend_leaderboard_caps(board_id);
    return (platform_sdk_leaderboard_caps_t){
        .can_read = (bits & 1) != 0,
        .can_write = (bits & 2) != 0,
        .needs_login = (bits & 4) != 0,
        .native_popup = (bits & 8) != 0,
    };
}

static platform_sdk_result_t web_backend_leaderboard_submit(const char *board_id, int32_t scope, uint32_t value,
                                                            const char *extra, void *userdata) {
    (void)userdata;
    return platform_sdk_web_backend_leaderboard_submit(board_id, (int)scope, (double)value, extra) != 0
        ? PLATFORM_SDK_RESULT_OK
        : PLATFORM_SDK_RESULT_UNSUPPORTED;
}

static platform_sdk_result_t web_backend_leaderboard_fetch(const char *board_id, int32_t scope, void *userdata) {
    (void)userdata;
    return platform_sdk_web_backend_leaderboard_fetch(board_id, (int)scope) != 0
        ? PLATFORM_SDK_RESULT_OK
        : PLATFORM_SDK_RESULT_UNSUPPORTED;
}

static platform_sdk_result_t web_backend_leaderboard_open(const char *board_id, void *userdata) {
    (void)userdata;
    return platform_sdk_web_backend_leaderboard_open(board_id) != 0
        ? PLATFORM_SDK_RESULT_OK
        : PLATFORM_SDK_RESULT_UNSUPPORTED;
}

static void web_backend_destroy_core(void *userdata) {
    (void)userdata;
    platform_sdk_web_backend_destroy();
}

static void web_backend_destroy(void *userdata) {
    (void)userdata;
    platform_sdk_web_backend_destroy();
    platform_sdk_cloud_reset();
}

void platform_sdk_web_backend_core(platform_sdk_backend_t *backend) {
    backend->init = web_backend_init;
    backend->locale = web_backend_locale;
    backend->game_loading_progress = web_backend_game_loading_progress;
    backend->hide_loading_screen = web_backend_hide_loading_screen;
    backend->game_loading_finished = web_backend_game_loading_finished;
    backend->game_ready = web_backend_game_ready;
    backend->gameplay_start = web_backend_gameplay_start;
    backend->gameplay_stop = web_backend_gameplay_stop;
    backend->measure = web_backend_measure;
    backend->sound_switches = web_backend_sound_switches;
    backend->set_sound_muted = web_backend_set_sound_muted;
    backend->show_rewarded = web_backend_show_rewarded;
    backend->destroy = web_backend_destroy_core;
}

void platform_sdk_web_backend_social(platform_sdk_backend_t *backend) {
    platform_sdk_web_bind_social(
        (platform_sdk_web_fn)platform_sdk_web_complete_login, (platform_sdk_web_fn)platform_sdk_web_set_player,
        (platform_sdk_web_fn)platform_sdk_web_leaderboard_generation, platform_sdk_web_leaderboard_begin,
        (platform_sdk_web_fn)platform_sdk_web_leaderboard_row,
        (platform_sdk_web_fn)platform_sdk_web_complete_leaderboard_submit,
        (platform_sdk_web_fn)platform_sdk_web_complete_leaderboard_fetch);
    backend->login = web_backend_login;
    backend->leaderboard_caps = web_backend_leaderboard_caps;
    backend->leaderboard_submit = web_backend_leaderboard_submit;
    backend->leaderboard_fetch = web_backend_leaderboard_fetch;
    backend->leaderboard_open = web_backend_leaderboard_open;
}

void platform_sdk_web_backend_banner(platform_sdk_backend_t *backend) {
    backend->show_banner = web_backend_show_banner;
    backend->hide_banner = web_backend_hide_banner;
}

void platform_sdk_web_backend_interstitial(platform_sdk_backend_t *backend) {
    platform_sdk_web_bind_interstitial((platform_sdk_web_fn)platform_sdk_web_complete_interstitial);
    backend->show_interstitial = web_backend_show_interstitial;
}

void platform_sdk_install_web(const platform_sdk_backend_t *backend) {
    platform_sdk_web_install_portal_hooks();
    platform_sdk_set_backend(backend, NULL);
}

void platform_sdk_install_web_backend_core(void) {
    platform_sdk_backend_t backend = {0};
    platform_sdk_web_backend_core(&backend);
    platform_sdk_install_web(&backend);
}

void platform_sdk_install_web_backend(void) {
    platform_sdk_web_install_portal_hooks();
    platform_sdk_cloud_install_web_backend();
    platform_sdk_backend_t backend = {0};
    platform_sdk_web_backend_core(&backend);
    platform_sdk_web_backend_social(&backend);
    platform_sdk_web_backend_banner(&backend);
    platform_sdk_web_backend_interstitial(&backend);
    backend.destroy = web_backend_destroy;
    platform_sdk_set_backend(&backend, NULL);
}

#else

void platform_sdk_install_web_backend(void) {}
void platform_sdk_install_web_backend_core(void) {}
void platform_sdk_web_backend_core(platform_sdk_backend_t *backend) { (void)backend; }
void platform_sdk_web_backend_social(platform_sdk_backend_t *backend) { (void)backend; }
void platform_sdk_web_backend_banner(platform_sdk_backend_t *backend) { (void)backend; }
void platform_sdk_web_backend_interstitial(platform_sdk_backend_t *backend) { (void)backend; }
void platform_sdk_install_web(const platform_sdk_backend_t *backend) { (void)backend; }

#endif
