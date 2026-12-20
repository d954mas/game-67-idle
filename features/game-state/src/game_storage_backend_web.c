#include "game_storage_backend.h"

#include "game_storage_web.h"
#include "log/nt_log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef GAME_STORAGE_APP_ID
#error "GAME_STORAGE_APP_ID must be defined via CMake"
#endif

#define GAME_STORAGE_KEY_MAX 256

static void set_error(char *error, int error_cap, const char *message) {
    if (error != NULL && error_cap > 0) {
        (void)snprintf(error, (size_t)error_cap, "%s", message);
    }
}

/* Same `message (channel value)` shape as the native backend, so one reading
   habit covers both platforms. */
static void set_error_reason(
    char *error, int error_cap, const char *message, const char *reason,
    const char *note) {
    if (error == NULL || error_cap <= 0) {
        return;
    }
    char parenthetical[GAME_STORAGE_WEB_REASON_MAX + 4];
    if (reason != NULL && reason[0] != '\0') {
        (void)snprintf(parenthetical, sizeof parenthetical, " (%s)", reason);
    } else {
        parenthetical[0] = '\0';
    }
    /* The reason stays with the clause it explains, not trailing off the end. */
    (void)snprintf(
        error, (size_t)error_cap, "%s%s%s%s", message, parenthetical,
        note != NULL ? "; " : "", note != NULL ? note : "");
}

/* Log lines have no empty-reason branch to fall back to. */
static const char *reason_or_unknown(const char *reason) {
    return (reason != NULL && reason[0] != '\0') ? reason : "no reason reported";
}

static bool is_safe_segment(const char *value) {
    if (value == NULL || value[0] == '\0') {
        return false;
    }
    for (const char *p = value; *p != '\0'; ++p) {
        const char c = *p;
        const bool safe =
            (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') ||
            c == '_' || c == '-';
        if (!safe) {
            return false;
        }
    }
    return true;
}

static bool resolve_key(
    const char *slot, char *out, size_t out_cap,
    char *error, int error_cap) {
    if (!is_safe_segment(slot)) {
        set_error(error, error_cap, "storage slot must be a simple name");
        return false;
    }
    if (snprintf(out, out_cap, "%s/save/%s", GAME_STORAGE_APP_ID, slot) >=
        (int)out_cap) {
        set_error(error, error_cap, "resolved storage key is too long");
        return false;
    }
    return true;
}

/* No filesystem on web: the slot IS a localStorage key. Accepted and ignored so
   the launch flag means the same thing on every platform -- nothing. */
bool game_storage_set_root(const char *absolute_path) {
    (void)absolute_path;
    return true;
}

bool game_storage_backend_write(
    const char *slot, const char *text, char *error, int error_cap, bool may_wait) {
    /* Ignored here, deliberately. localStorage is synchronous and the failures
       it reports -- quota exhausted, private mode -- do not clear by waiting,
       so there is nothing to wait FOR. The browser main thread could not block
       for it anyway. See game_storage_write_blocking in game_storage.h. */
    (void)may_wait;
    char key[GAME_STORAGE_KEY_MAX];
    if (!resolve_key(slot, key, sizeof key, error, error_cap)) {
        return false;
    }
    if (strlen(text) > (size_t)GAME_STORAGE_MAX_BYTES) {
        set_error(error, error_cap, "storage text is too large");
        return false;
    }
    char reason[GAME_STORAGE_WEB_REASON_MAX] = {0};
    if (!game_storage_web_save(key, text, reason, (int)sizeof reason)) {
        set_error_reason(
            error, error_cap, "failed to write browser storage", reason, NULL);
        return false;
    }
    return true;
}

bool game_storage_backend_read(
    const char *slot, char **out, game_storage_read_status_t *status,
    char *error, int error_cap) {
    char key[GAME_STORAGE_KEY_MAX];
    if (!resolve_key(slot, key, sizeof key, error, error_cap)) {
        return false;
    }
    int web_status = GAME_STORAGE_READ_ERROR;
    char reason[GAME_STORAGE_WEB_REASON_MAX] = {0};
    char *data = game_storage_web_load(
        key, (size_t)GAME_STORAGE_MAX_BYTES, &web_status, reason,
        (int)sizeof reason);
    if (data != NULL) {
        *out = data;
        if (status != NULL) {
            *status = GAME_STORAGE_READ_OK;
        }
        return true;
    }
    if (web_status == GAME_STORAGE_READ_ABSENT) {
        if (status != NULL) {
            *status = GAME_STORAGE_READ_ABSENT;
        }
        set_error(error, error_cap, "browser storage has no such slot");
        return false;
    }
    if (web_status == GAME_STORAGE_READ_UNAVAILABLE) {
        if (status != NULL) { *status = GAME_STORAGE_READ_UNAVAILABLE; }
        set_error_reason(error, error_cap, "browser storage unavailable", reason, "stored data untouched");
        return false;
    }
    const game_storage_read_status_t read_status =
        web_status == GAME_STORAGE_READ_ERROR
            ? GAME_STORAGE_READ_ERROR
            : GAME_STORAGE_READ_ERROR_PRESERVED;
    if (status != NULL) {
        *status = read_status;
    }
    if (read_status == GAME_STORAGE_READ_ERROR) {
        set_error_reason(
            error, error_cap, "failed to read browser storage", reason,
            "quarantine copy verified");
        nt_log_warn(
            "game_storage: read slot '%s' failed (%s); quarantine copy verified (web)",
            slot, reason_or_unknown(reason));
    } else {
        set_error_reason(
            error, error_cap, "failed to read browser storage", reason,
            "primary preserved without quarantine");
        nt_log_warn(
            "game_storage: read slot '%s' failed (%s); primary preserved, quarantine unavailable (web)",
            slot, reason_or_unknown(reason));
    }
    return false;
}

bool game_storage_backend_exists(const char *slot) {
    char key[GAME_STORAGE_KEY_MAX];
    return resolve_key(slot, key, sizeof key, NULL, 0) &&
           game_storage_web_key_exists(key) != 0;
}

bool game_storage_backend_read_head(const char *slot, char *out, int cap) {
    char key[GAME_STORAGE_KEY_MAX];
    return resolve_key(slot, key, sizeof key, NULL, 0) &&
           game_storage_web_read_head(key, out, cap) != 0;
}

bool game_storage_backend_write_backup(
    const char *slot, char *error, int error_cap) {
    char key[GAME_STORAGE_KEY_MAX];
    return resolve_key(slot, key, sizeof key, error, error_cap);
}

bool game_storage_backend_read_backup(
    const char *slot, char **out, char *error, int error_cap) {
    (void)slot;
    (void)out;
    set_error(error, error_cap, "web has no backup slot");
    return false;
}

static bool resolve_premigration_key(
    const char *slot, game_storage_premigration_t kind, char *out, size_t out_cap,
    char *error, int error_cap) {
    char key[GAME_STORAGE_KEY_MAX];
    if (!resolve_key(slot, key, sizeof key, error, error_cap)) {
        return false;
    }
    if (snprintf(out, out_cap, "%s%s", key, game_storage_premigration_suffix(kind)) >= (int)out_cap) {
        set_error(error, error_cap, "resolved storage key is too long");
        return false;
    }
    return true;
}

bool game_storage_backend_write_premigration(
    const char *slot, game_storage_premigration_t kind, const char *text, char *error, int error_cap) {
    char key[GAME_STORAGE_KEY_MAX];
    if (!resolve_premigration_key(slot, kind, key, sizeof key, error, error_cap)) {
        return false;
    }
    char reason[GAME_STORAGE_WEB_REASON_MAX] = {0};
    if (!game_storage_web_save(key, text, reason, (int)sizeof reason)) {
        set_error_reason(
            error, error_cap, "failed to write browser storage", reason, NULL);
        return false;
    }
    return true;
}

bool game_storage_backend_read_premigration(
    const char *slot, game_storage_premigration_t kind, char **out, char *error, int error_cap) {
    char key[GAME_STORAGE_KEY_MAX];
    if (!resolve_premigration_key(slot, kind, key, sizeof key, error, error_cap)) {
        return false;
    }
    int web_status = GAME_STORAGE_READ_ERROR;
    char reason[GAME_STORAGE_WEB_REASON_MAX] = {0};
    char *data = game_storage_web_load(
        key, (size_t)GAME_STORAGE_MAX_BYTES, &web_status, reason,
        (int)sizeof reason);
    if (data == NULL) {
        set_error_reason(
            error, error_cap, "failed to read browser storage", reason, NULL);
        return false;
    }
    *out = data;
    return true;
}

bool game_storage_backend_premigration_exists(const char *slot, game_storage_premigration_t kind) {
    char key[GAME_STORAGE_KEY_MAX];
    return resolve_premigration_key(slot, kind, key, sizeof key, NULL, 0) &&
           game_storage_web_key_exists(key) != 0;
}

bool game_storage_backend_remove_premigration(
    const char *slot, game_storage_premigration_t kind, char *error, int error_cap) {
    char key[GAME_STORAGE_KEY_MAX];
    if (!resolve_premigration_key(slot, kind, key, sizeof key, error, error_cap)) {
        return false;
    }
    char reason[GAME_STORAGE_WEB_REASON_MAX] = {0};
    if (!game_storage_web_remove(key, reason, (int)sizeof reason)) {
        set_error_reason(
            error, error_cap, "failed to remove browser storage", reason, NULL);
        return false;
    }
    return true;
}

bool game_storage_backend_quarantine(
    const char *slot, char *error, int error_cap) {
    char key[GAME_STORAGE_KEY_MAX];
    if (!resolve_key(slot, key, sizeof key, error, error_cap)) {
        return false;
    }
    /* A quarantine that cannot be made holds every write, so its reason is what
       says whether that hold can ever clear. */
    char reason[GAME_STORAGE_WEB_REASON_MAX] = {0};
    if (!game_storage_web_quarantine(key, reason, (int)sizeof reason)) {
        set_error_reason(
            error, error_cap, "failed to create verified quarantine copy",
            reason, NULL);
        return false;
    }
    return true;
}

bool game_storage_backend_probe(char *error, int error_cap) {
    char key[GAME_STORAGE_KEY_MAX];
    if (snprintf(key, sizeof key, "%s/__probe", GAME_STORAGE_APP_ID) >=
        (int)sizeof key) {
        set_error(error, error_cap, "resolved probe key is too long");
        return false;
    }
    char reason[GAME_STORAGE_WEB_REASON_MAX] = {0};
    if (!game_storage_web_probe(key, reason, (int)sizeof reason)) {
        set_error_reason(
            error, error_cap, "browser storage is not persistent", reason, NULL);
        return false;
    }
    return true;
}

bool game_storage_backend_list(
    const char *prefix, bool (*visit)(const char *slot, void *user), void *user) {
    char key_prefix[GAME_STORAGE_KEY_MAX];
    if (snprintf(key_prefix, sizeof key_prefix, "%s/save/", GAME_STORAGE_APP_ID) >=
        (int)sizeof key_prefix) {
        return false;
    }
    char reason[GAME_STORAGE_WEB_REASON_MAX] = {0};
    char *keys = game_storage_web_keys(reason, (int)sizeof reason);
    if (keys == NULL) {
        nt_log_warn("game_storage: listing browser storage failed (%s)", reason_or_unknown(reason));
        return false;
    }
    const size_t key_prefix_length = strlen(key_prefix);
    const size_t prefix_length = strlen(prefix);
    bool keep_going = true;
    for (char *line = keys; keep_going && line != NULL;) {
        char *end = strchr(line, '\n');
        if (end != NULL) {
            *end = '\0';
        }
        /* The '/' after APP_ID keeps "app" from matching "app2/save/..." keys;
           the segment check drops side copies such as "<slot>.corrupt". */
        if (strncmp(line, key_prefix, key_prefix_length) == 0) {
            const char *slot = line + key_prefix_length;
            if (strncmp(slot, prefix, prefix_length) == 0 && is_safe_segment(slot)) {
                keep_going = visit(slot, user);
            }
        }
        line = end != NULL ? end + 1 : NULL;
    }
    free(keys);
    return true;
}

bool game_storage_backend_remove(const char *slot, char *error, int error_cap) {
    char key[GAME_STORAGE_KEY_MAX];
    if (!resolve_key(slot, key, sizeof key, error, error_cap)) {
        return false;
    }
    char reason[GAME_STORAGE_WEB_REASON_MAX] = {0};
    if (!game_storage_web_remove(key, reason, (int)sizeof reason)) {
        set_error_reason(error, error_cap, "failed to remove browser storage", reason, NULL);
        return false;
    }
    return true;
}
