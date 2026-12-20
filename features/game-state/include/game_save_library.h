#ifndef GAME_SAVE_LIBRARY_H
#define GAME_SAVE_LIBRARY_H

#include <stdbool.h>
#include <stdint.h>

/* Named snapshots beside the registered resume save: manual saves, a quick
   ring and an auto ring. Each one is the storage slot "save-<id>": a short
   header, a blank line, then the game_save_export_string() document. The list
   is a storage scan, so there is no index to drift. The game decides when to
   save, what meta to write and where saving is refused. A group names one
   playthrough: each ring rotates only among the saves of its own group, and
   all rings together are capped, so old playthroughs cannot fill the store. */

typedef enum {
    GAME_SAVE_MANUAL = 0,
    GAME_SAVE_QUICK = 1,
    GAME_SAVE_AUTO = 2,
} game_save_kind_t;

typedef struct {
    char id[24];
    game_save_kind_t kind;
    char name[64];
    char group[32];
    int64_t saved_at_ms;  /* wall clock */
    int64_t playtime_ms;
    char meta[192];       /* opaque game text, one line */
    bool has_thumb;       /* a thumbnail is stored; list does not decode it */
    bool readable;        /* false: header broken or slot unreadable; load refuses, delete works */
} game_save_entry_t;

/* Ring sizes per group, and ring_total: quick and auto saves of every group
   together. A ring save that would pass ring_total first deletes the oldest
   ring saves of other groups; manual saves are never deleted. Defaults: 1
   quick, 3 auto, 12 in all. */
void game_save_library_config(int quick_keep, int auto_keep, int ring_total);

/* Newest first; group NULL lists every save, else only the readable saves of
   that group. When more than cap match, the newest cap. Returns the count
   written. Reads each save's header only and changes nothing. */
int game_save_library_list(const char *group, game_save_entry_t *out, int cap);

/* The newest readable save of kind in group (NULL = ""), however many saves
   exist; false when there is none. Headers only. */
bool game_save_library_newest(game_save_kind_t kind, const char *group, game_save_entry_t *out);

/* true when any save exists, readable or not; reads no save. */
bool game_save_library_any(void);

/* overwrite_id NULL: a manual save gets a new id; quick and auto take a free
   new id while the group's ring has room, else replace the group's oldest of
   that kind. name, group and meta are single lines that fit their entry fields
   (NULL = empty). thumb is an opaque image blob (NULL/0 = none) stored
   base64 in the save's own header, so it rotates and deletes with the save; if
   the write fails the save is retried once without it. id_out (nullable)
   holds an entry id. */
bool game_save_library_save(game_save_kind_t kind, const char *overwrite_id, const char *group,
                            const char *name, const char *meta, const uint8_t *thumb, int thumb_len,
                            char *id_out, char *err, int cap);

/* Decodes the save's thumbnail into out. false: no thumbnail, corrupt, or
   larger than cap. */
bool game_save_library_thumb(const char *id, uint8_t *out, int cap, int *out_len, char *err, int err_cap);

/* Replaces the live state through game_save_import_string (migrations run; a
   save from a newer build is refused with the state untouched), then writes
   the resume save. true = the live state was replaced; a failed resume write
   is retried by the autosave tick like any other. */
bool game_save_library_load(const char *id, char *err, int cap);

bool game_save_library_delete(const char *id, char *err, int cap);

#endif /* GAME_SAVE_LIBRARY_H */
