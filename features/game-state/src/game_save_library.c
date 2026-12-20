#include "game_save_library.h"

#include "game_save.h"
#include "game_storage.h"
#include "log/nt_log.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SLOT_PREFIX "save-"
#define HEADER_MAGIC "NTSAVE 1\n"
#define SLOT_MAX 32

static const char *const k_kind_names[] = {"manual", "quick", "auto"};
static const char k_ring_letters[] = {'m', 'q', 'a'};
static int s_keep[] = {0, 1, 3};

static void set_error(char *err, int cap, const char *message) {
    if (err != NULL && cap > 0) {
        (void)snprintf(err, (size_t)cap, "%s", message);
    }
}

static void copy_value(char *out, size_t out_cap, const char *value, size_t length) {
    if (length >= out_cap) {
        length = out_cap - 1U;
    }
    memcpy(out, value, length);
    out[length] = '\0';
}

/* Fills the entry's header fields; returns the document after the blank line,
   or NULL when the header is broken. Unknown keys are skipped so a later
   header can add fields. */
static const char *parse_header(const char *text, game_save_entry_t *entry) {
    const size_t magic_length = strlen(HEADER_MAGIC);
    if (strncmp(text, HEADER_MAGIC, magic_length) != 0) {
        return NULL;
    }
    const char *line = text + magic_length;
    while (*line != '\n') {
        const char *end = strchr(line, '\n');
        const char *eq = end != NULL ? memchr(line, '=', (size_t)(end - line)) : NULL;
        if (eq == NULL) {
            return NULL;
        }
        const size_t key_length = (size_t)(eq - line);
        const char *value = eq + 1;
        const size_t value_length = (size_t)(end - value);
        if (key_length == 4 && strncmp(line, "kind", 4) == 0) {
            for (int kind = 0; kind < 3; kind++) {
                if (value_length == strlen(k_kind_names[kind]) &&
                    strncmp(value, k_kind_names[kind], value_length) == 0) {
                    entry->kind = (game_save_kind_t)kind;
                }
            }
        } else if (key_length == 4 && strncmp(line, "name", 4) == 0) {
            copy_value(entry->name, sizeof entry->name, value, value_length);
        } else if (key_length == 5 && strncmp(line, "group", 5) == 0) {
            copy_value(entry->group, sizeof entry->group, value, value_length);
        } else if (key_length == 4 && strncmp(line, "meta", 4) == 0) {
            copy_value(entry->meta, sizeof entry->meta, value, value_length);
        } else if (key_length == 8 && strncmp(line, "saved_at", 8) == 0) {
            entry->saved_at_ms = strtoll(value, NULL, 10);
        } else if (key_length == 11 && strncmp(line, "playtime_ms", 11) == 0) {
            entry->playtime_ms = strtoll(value, NULL, 10);
        }
        line = end + 1;
    }
    return line + 1;
}

/* Returns the stored text (free()) or NULL when the slot cannot be read; the
   entry is filled either way. */
static char *read_entry(const char *slot, game_save_entry_t *entry, const char **document,
                        char *err, int cap) {
    memset(entry, 0, sizeof *entry);
    copy_value(entry->id, sizeof entry->id, slot + strlen(SLOT_PREFIX),
               strlen(slot + strlen(SLOT_PREFIX)));
    char *text = NULL;
    if (!game_storage_read(slot, &text, NULL, err, cap)) {
        return NULL;
    }
    const char *body = parse_header(text, entry);
    entry->readable = body != NULL;
    if (document != NULL) {
        *document = body;
    }
    return text;
}

static bool slot_for(const char *id, char slot[SLOT_MAX], char *err, int cap) {
    if (snprintf(slot, SLOT_MAX, SLOT_PREFIX "%s", id) >= SLOT_MAX) {
        set_error(err, cap, "save id is too long");
        return false;
    }
    return true;
}

void game_save_library_config(int quick_keep, int auto_keep) {
    s_keep[GAME_SAVE_QUICK] = quick_keep;
    s_keep[GAME_SAVE_AUTO] = auto_keep;
}

static bool newer(const game_save_entry_t *a, const game_save_entry_t *b) {
    return a->saved_at_ms != b->saved_at_ms ? a->saved_at_ms > b->saved_at_ms
                                            : strcmp(a->id, b->id) > 0;
}

static int compare_newest_first(const void *a, const void *b) {
    return newer(a, b) ? -1 : newer(b, a) ? 1 : 0;
}

typedef struct {
    game_save_entry_t *out;
    int cap;
    int count;
} list_ctx_t;

static bool collect(const char *slot, void *user) {
    list_ctx_t *ctx = user;
    game_save_entry_t entry;
    free(read_entry(slot, &entry, NULL, NULL, 0));
    if (ctx->count < ctx->cap) {
        ctx->out[ctx->count++] = entry;
        return true;
    }
    int oldest = 0;
    for (int i = 1; i < ctx->count; i++) {
        if (newer(&ctx->out[oldest], &ctx->out[i])) {
            oldest = i;
        }
    }
    if (newer(&entry, &ctx->out[oldest])) {
        ctx->out[oldest] = entry;
    }
    return true;
}

int game_save_library_list(game_save_entry_t *out, int cap) {
    list_ctx_t ctx = {out, cap, 0};
    if (cap <= 0) {
        return 0;
    }
    (void)game_storage_list(SLOT_PREFIX, collect, &ctx);
    qsort(out, (size_t)ctx.count, sizeof *out, compare_newest_first);
    return ctx.count;
}

/* A new id while the group's ring has room, else the oldest of that kind and group. */
typedef struct {
    game_save_kind_t kind;
    const char *group;
    int count;
    int64_t oldest_at;
    char oldest_id[24];
} ring_ctx_t;

static bool scan_ring(const char *slot, void *user) {
    ring_ctx_t *ctx = user;
    game_save_entry_t entry;
    free(read_entry(slot, &entry, NULL, NULL, 0));
    if (!entry.readable || entry.kind != ctx->kind || strcmp(entry.group, ctx->group) != 0) {
        return true;
    }
    if (ctx->count++ == 0 || entry.saved_at_ms < ctx->oldest_at) {
        ctx->oldest_at = entry.saved_at_ms;
        memcpy(ctx->oldest_id, entry.id, sizeof ctx->oldest_id);
    }
    return true;
}

static void pick_new_id(game_save_kind_t kind, int64_t saved_at, char *id, size_t id_cap) {
    for (uint64_t stamp = (uint64_t)saved_at;; stamp++) {
        char slot[SLOT_MAX];
        (void)snprintf(id, id_cap, "%c%llx", k_ring_letters[kind], (unsigned long long)stamp);
        (void)snprintf(slot, sizeof slot, SLOT_PREFIX "%s", id);
        if (!game_storage_exists(slot)) {
            return;
        }
    }
}

bool game_save_library_save(game_save_kind_t kind, const char *overwrite_id, const char *group,
                            const char *name, const char *meta, char *id_out, char *err, int cap) {
    game_save_entry_t entry;
    group = group != NULL ? group : "";
    name = name != NULL ? name : "";
    meta = meta != NULL ? meta : "";
    if (strlen(group) >= sizeof entry.group || strlen(name) >= sizeof entry.name ||
        strlen(meta) >= sizeof entry.meta || strpbrk(group, "\r\n") != NULL ||
        strpbrk(name, "\r\n") != NULL || strpbrk(meta, "\r\n") != NULL) {
        set_error(err, cap, "save group, name or meta is too long or not one line");
        return false;
    }
    const int64_t saved_at = game_save_wall_ms();
    if (overwrite_id != NULL) {
        copy_value(entry.id, sizeof entry.id, overwrite_id, strlen(overwrite_id));
    } else if (kind == GAME_SAVE_MANUAL) {
        pick_new_id(kind, saved_at, entry.id, sizeof entry.id);
    } else {
        ring_ctx_t ring = {.kind = kind, .group = group};
        (void)game_storage_list(SLOT_PREFIX, scan_ring, &ring);
        if (ring.count >= s_keep[kind] && ring.count > 0) {
            memcpy(entry.id, ring.oldest_id, sizeof entry.id);
        } else {
            pick_new_id(kind, saved_at, entry.id, sizeof entry.id);
        }
    }
    char slot[SLOT_MAX];
    if (!slot_for(entry.id, slot, err, cap)) {
        return false;
    }
    char *document = game_save_export_string(err, cap);
    if (document == NULL) {
        return false;
    }
    char header[512];
    const int header_length = snprintf(
        header, sizeof header,
        HEADER_MAGIC "kind=%s\ngroup=%s\nname=%s\nsaved_at=%lld\nplaytime_ms=%lld\nmeta=%s\n\n",
        k_kind_names[kind], group, name, (long long)saved_at, (long long)game_save_playtime_ms(), meta);
    const size_t document_length = strlen(document);
    char *text = malloc((size_t)header_length + document_length + 1U);
    if (text == NULL) {
        free(document);
        set_error(err, cap, "failed to allocate save");
        return false;
    }
    memcpy(text, header, (size_t)header_length);
    memcpy(text + header_length, document, document_length + 1U);
    free(document);
    /* An explicit save may wait out a briefly refused rename: a hitch beats a lost save. */
    const bool ok = game_storage_write_blocking(slot, text, err, cap);
    free(text);
    if (ok && id_out != NULL) {
        (void)snprintf(id_out, sizeof entry.id, "%s", entry.id);
    }
    return ok;
}

bool game_save_library_load(const char *id, char *err, int cap) {
    char slot[SLOT_MAX];
    if (!slot_for(id, slot, err, cap)) {
        return false;
    }
    game_save_entry_t entry;
    const char *document = NULL;
    char *text = read_entry(slot, &entry, &document, err, cap);
    if (text == NULL) {
        return false;
    }
    if (document == NULL) {
        free(text);
        set_error(err, cap, "save is unreadable");
        return false;
    }
    const bool ok = game_save_import_string(document, err, cap);
    free(text);
    char flush_error[128] = {0};
    if (ok && !game_save_flush(flush_error, (int)sizeof flush_error)) {
        nt_log_warn("game_save_library: loaded '%s', resume save not written yet (%s)", id,
                    flush_error);
    }
    return ok;
}

bool game_save_library_delete(const char *id, char *err, int cap) {
    char slot[SLOT_MAX];
    return slot_for(id, slot, err, cap) && game_storage_remove(slot, err, cap);
}
