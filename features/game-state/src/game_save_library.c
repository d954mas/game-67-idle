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
/* Covers every header line before the thumbnail, which is written last. */
#define HEAD_BYTES 640

static const char *const k_kind_names[] = {"manual", "quick", "auto"};
static const char k_ring_letters[] = {'m', 'q', 'a'};
static int s_keep[] = {0, 1, 3};
static int s_ring_total = 12;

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

static const char k_b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static size_t b64_encode(const uint8_t *in, size_t n, char *out) {
    size_t o = 0;
    for (size_t i = 0; i < n; i += 3) {
        const uint32_t v = (uint32_t)in[i] << 16 | (i + 1 < n ? (uint32_t)in[i + 1] << 8 : 0U) |
                           (i + 2 < n ? in[i + 2] : 0U);
        out[o++] = k_b64[v >> 18];
        out[o++] = k_b64[(v >> 12) & 63U];
        out[o++] = i + 1 < n ? k_b64[(v >> 6) & 63U] : '=';
        out[o++] = i + 2 < n ? k_b64[v & 63U] : '=';
    }
    return o;
}

/* Strict padded base64; returns the byte count or -1 on bad input or when out is too small. */
static int b64_decode(const char *in, size_t n, uint8_t *out, int cap) {
    if (n % 4U != 0U) {
        return -1;
    }
    size_t o = 0;
    for (size_t i = 0; i < n; i += 4) {
        uint32_t v = 0;
        int pad = 0;
        for (int j = 0; j < 4; j++) {
            const char *p = in[i + (size_t)j] != '\0' ? strchr(k_b64, in[i + (size_t)j]) : NULL;
            if (in[i + (size_t)j] == '=' && i + 4U == n && j >= 2) {
                pad++;
                v <<= 6;
            } else if (p != NULL && pad == 0) {
                v = v << 6 | (uint32_t)(p - k_b64);
            } else {
                return -1;
            }
        }
        for (int j = 0; j < 3 - pad; j++) {
            if (o >= (size_t)cap) {
                return -1;
            }
            out[o++] = (uint8_t)(v >> (16 - 8 * j));
        }
    }
    return (int)o;
}

/* Fills the entry's header fields; returns the document after the blank line,
   or NULL when the header is broken. Unknown keys are skipped so a later
   header can add fields. thumb (nullable) receives the raw base64 value. A
   head read may end inside the thumbnail line; the header counts as whole then. */
static const char *parse_header(const char *text, game_save_entry_t *entry, const char **thumb,
                                size_t *thumb_length) {
    const size_t magic_length = strlen(HEADER_MAGIC);
    if (strncmp(text, HEADER_MAGIC, magic_length) != 0) {
        return NULL;
    }
    const char *line = text + magic_length;
    while (*line != '\n') {
        const char *end = strchr(line, '\n');
        const bool cut = end == NULL && strncmp(line, "thumb=", 6) == 0;
        if (cut) {
            end = line + strlen(line);
        }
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
        } else if (key_length == 5 && strncmp(line, "thumb", 5) == 0) {
            entry->has_thumb = value_length > 0;
            if (thumb != NULL) {
                *thumb = value;
                *thumb_length = value_length;
            }
        } else if (key_length == 8 && strncmp(line, "saved_at", 8) == 0) {
            entry->saved_at_ms = strtoll(value, NULL, 10);
        } else if (key_length == 11 && strncmp(line, "playtime_ms", 11) == 0) {
            entry->playtime_ms = strtoll(value, NULL, 10);
        }
        if (cut) {
            return end;
        }
        line = end + 1;
    }
    return line + 1;
}

/* Returns the stored text (free()) or NULL when the slot cannot be read; the
   entry is filled either way. */
static char *read_entry(const char *slot, game_save_entry_t *entry, const char **document,
                        const char **thumb, size_t *thumb_length, char *err, int cap) {
    memset(entry, 0, sizeof *entry);
    copy_value(entry->id, sizeof entry->id, slot + strlen(SLOT_PREFIX),
               strlen(slot + strlen(SLOT_PREFIX)));
    char *text = NULL;
    if (!game_storage_read(slot, &text, NULL, err, cap)) {
        return NULL;
    }
    const char *body = parse_header(text, entry, thumb, thumb_length);
    entry->readable = body != NULL;
    if (document != NULL) {
        *document = body;
    }
    return text;
}

/* The header fields alone, from the slot's head: a listing neither reads a whole
   save nor quarantines a slot it fails to read. */
static void read_head(const char *slot, game_save_entry_t *entry) {
    char head[HEAD_BYTES];
    memset(entry, 0, sizeof *entry);
    copy_value(entry->id, sizeof entry->id, slot + strlen(SLOT_PREFIX),
               strlen(slot + strlen(SLOT_PREFIX)));
    entry->readable = game_storage_read_head(slot, head, (int)sizeof head) &&
                      parse_header(head, entry, NULL, NULL) != NULL;
}

static bool slot_for(const char *id, char slot[SLOT_MAX], char *err, int cap) {
    if (snprintf(slot, SLOT_MAX, SLOT_PREFIX "%s", id) >= SLOT_MAX) {
        set_error(err, cap, "save id is too long");
        return false;
    }
    return true;
}

void game_save_library_config(int quick_keep, int auto_keep, int ring_total) {
    s_keep[GAME_SAVE_QUICK] = quick_keep;
    s_keep[GAME_SAVE_AUTO] = auto_keep;
    s_ring_total = ring_total;
}

static bool newer(const game_save_entry_t *a, const game_save_entry_t *b) {
    return a->saved_at_ms != b->saved_at_ms ? a->saved_at_ms > b->saved_at_ms
                                            : strcmp(a->id, b->id) > 0;
}

static int compare_newest_first(const void *a, const void *b) {
    return newer(a, b) ? -1 : newer(b, a) ? 1 : 0;
}

typedef struct {
    const char *group;
    game_save_entry_t *out;
    int cap;
    int count;
} list_ctx_t;

static bool collect(const char *slot, void *user) {
    list_ctx_t *ctx = user;
    game_save_entry_t entry;
    read_head(slot, &entry);
    if (ctx->group != NULL && (!entry.readable || strcmp(entry.group, ctx->group) != 0)) {
        return true;
    }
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

int game_save_library_list(const char *group, game_save_entry_t *out, int cap) {
    list_ctx_t ctx = {group, out, cap, 0};
    if (cap <= 0) {
        return 0;
    }
    (void)game_storage_list(SLOT_PREFIX, collect, &ctx);
    qsort(out, (size_t)ctx.count, sizeof *out, compare_newest_first);
    return ctx.count;
}

/* The readable saves of one kind in one group: how many, the oldest and the newest. */
typedef struct {
    game_save_kind_t kind;
    const char *group;
    int count;
    game_save_entry_t oldest, newest;
} ring_ctx_t;

static bool scan_ring(const char *slot, void *user) {
    ring_ctx_t *ctx = user;
    game_save_entry_t entry;
    read_head(slot, &entry);
    if (!entry.readable || entry.kind != ctx->kind || strcmp(entry.group, ctx->group) != 0) {
        return true;
    }
    if (ctx->count == 0 || newer(&ctx->oldest, &entry)) {
        ctx->oldest = entry;
    }
    if (ctx->count == 0 || newer(&entry, &ctx->newest)) {
        ctx->newest = entry;
    }
    ctx->count++;
    return true;
}

bool game_save_library_newest(game_save_kind_t kind, const char *group, game_save_entry_t *out) {
    ring_ctx_t ring = {.kind = kind, .group = group != NULL ? group : ""};
    (void)game_storage_list(SLOT_PREFIX, scan_ring, &ring);
    if (ring.count > 0) {
        *out = ring.newest;
    }
    return ring.count > 0;
}

static bool stop_at_first(const char *slot, void *user) {
    (void)slot;
    *(bool *)user = true;
    return false;
}

bool game_save_library_any(void) {
    bool any = false;
    (void)game_storage_list(SLOT_PREFIX, stop_at_first, &any);
    return any;
}

/* Every readable ring save, and the oldest one outside group. */
typedef struct {
    const char *group;
    int count;
    bool other;
    game_save_entry_t oldest;
} rings_ctx_t;

static bool scan_rings(const char *slot, void *user) {
    rings_ctx_t *ctx = user;
    game_save_entry_t entry;
    read_head(slot, &entry);
    if (!entry.readable || entry.kind == GAME_SAVE_MANUAL) {
        return true;
    }
    ctx->count++;
    if (strcmp(entry.group, ctx->group) != 0 && (!ctx->other || newer(&ctx->oldest, &entry))) {
        ctx->oldest = entry;
        ctx->other = true;
    }
    return true;
}

/* Brings ring saves back under s_ring_total by dropping other groups' oldest; group's own rings are bounded by s_keep. */
static void evict_other_rings(const char *group) {
    for (;;) {
        rings_ctx_t rings = {.group = group};
        (void)game_storage_list(SLOT_PREFIX, scan_rings, &rings);
        char slot[SLOT_MAX];
        if (rings.count <= s_ring_total || !rings.other || !slot_for(rings.oldest.id, slot, NULL, 0) ||
            !game_storage_remove(slot, NULL, 0)) {
            return;
        }
    }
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
                            const char *name, const char *meta, const uint8_t *thumb, int thumb_len,
                            char *id_out, char *err, int cap) {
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
    if (overwrite_id != NULL && strlen(overwrite_id) >= sizeof entry.id) {
        set_error(err, cap, "save id is too long");
        return false;
    }
    const int64_t saved_at = game_save_wall_ms();
    if (overwrite_id != NULL && overwrite_id[0] != '\0') {
        copy_value(entry.id, sizeof entry.id, overwrite_id, strlen(overwrite_id));
    } else if (kind == GAME_SAVE_MANUAL) {
        pick_new_id(kind, saved_at, entry.id, sizeof entry.id);
    } else {
        ring_ctx_t ring = {.kind = kind, .group = group};
        (void)game_storage_list(SLOT_PREFIX, scan_ring, &ring);
        if (ring.count >= s_keep[kind] && ring.count > 0) {
            memcpy(entry.id, ring.oldest.id, sizeof entry.id);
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
    /* The thumbnail is optional: if the store refuses the larger write, keep the save without it. */
    bool ok = false;
    for (int attempt = thumb != NULL && thumb_len > 0 ? 0 : 1; attempt < 2 && !ok; attempt++) {
        const size_t b64_length = attempt == 0 ? ((size_t)thumb_len + 2U) / 3U * 4U : 0U;
        const size_t document_length = strlen(document);
        char *text = malloc(512U + b64_length + document_length);
        if (text == NULL) {
            free(document);
            set_error(err, cap, "failed to allocate save");
            return false;
        }
        int n = snprintf(text, 512U, HEADER_MAGIC "kind=%s\ngroup=%s\nname=%s\nsaved_at=%lld\nplaytime_ms=%lld\nmeta=%s\n",
                         k_kind_names[kind], group, name, (long long)saved_at,
                         (long long)game_save_playtime_ms(), meta);
        /* The thumbnail stays the last header line: a listing reads only the head. */
        if (attempt == 0) {
            memcpy(text + n, "thumb=", 6);
            n += 6 + (int)b64_encode(thumb, (size_t)thumb_len, text + n + 6);
            text[n++] = '\n';
        }
        text[n++] = '\n';
        memcpy(text + n, document, document_length + 1U);
        /* An explicit save may wait out a briefly refused rename: a hitch beats a lost save. */
        ok = game_storage_write_blocking(slot, text, err, cap);
        free(text);
    }
    free(document);
    /* Prune only after the new save landed: a failed save must not cost another run its ring save. */
    if (ok && kind != GAME_SAVE_MANUAL && (overwrite_id == NULL || overwrite_id[0] == '\0')) {
        evict_other_rings(group);
    }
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
    char *text = read_entry(slot, &entry, &document, NULL, NULL, err, cap);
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

bool game_save_library_thumb(const char *id, uint8_t *out, int cap, int *out_len, char *err, int err_cap) {
    char slot[SLOT_MAX];
    if (!slot_for(id, slot, err, err_cap)) {
        return false;
    }
    game_save_entry_t entry;
    const char *thumb = NULL;
    size_t thumb_length = 0;
    char *text = read_entry(slot, &entry, NULL, &thumb, &thumb_length, err, err_cap);
    if (text == NULL) {
        return false;
    }
    const int n = entry.has_thumb ? b64_decode(thumb, thumb_length, out, cap) : -1;
    free(text);
    if (n < 0) {
        set_error(err, err_cap, "save has no readable thumbnail");
        return false;
    }
    *out_len = n;
    return true;
}

bool game_save_library_delete(const char *id, char *err, int cap) {
    char slot[SLOT_MAX];
    return slot_for(id, slot, err, cap) && game_storage_remove(slot, err, cap);
}
