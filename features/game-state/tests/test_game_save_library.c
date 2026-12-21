/* System headers before Unity (unity_internals.h pulls in <stdnoreturn.h>). */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* clang-format off */
#include "cJSON.h"
#include "game_save.h"
#include "game_save_library.h"
#include "game_state_json.h"
#include "game_storage.h"
#include "unity.h"
/* clang-format on */

static int64_t g_wall_ms;
static int64_t test_mono(void) { return 0; }
static int64_t test_wall(void) { return g_wall_ms; }

/* `game` fragment v2 {coins}; v1 called the field `gold`. */
static int s_coins;
static bool s_fail_export;

static bool migrate_gold_to_coins(cJSON *frag, char *err, int cap) {
    cJSON *gold = cJSON_DetachItemFromObjectCaseSensitive(frag, "gold");
    if (!cJSON_IsNumber(gold)) {
        cJSON_Delete(gold);
        gsj_set_error(err, cap, "v1 has no gold");
        return false;
    }
    cJSON_AddItemToObject(frag, "coins", gold);
    return true;
}
static const GameSaveMigrateFn s_steps[] = {migrate_gold_to_coins};

static cJSON *game_to_json(void) {
    if (s_fail_export) {
        return NULL;
    }
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "coins", (double)s_coins);
    return o;
}
static bool game_from_json(const cJSON *json, char *err, int cap) {
    return gsj_read_int_range(json, "coins", 0, 1000000, &s_coins, err, cap);
}
static void game_reset(void) { s_coins = 0; }

static const GameSaveFragment s_game = {
    .id = "game",
    .version = 2,
    .steps = s_steps,
    .reset = game_reset,
    .to_json = game_to_json,
    .from_json = game_from_json,
};

static bool remove_slot(const char *slot, void *user) {
    (void)user;
    TEST_ASSERT_TRUE(game_storage_remove(slot, NULL, 0));
    return true;
}

static void put_raw(const char *id, const char *text) {
    char slot[64];
    (void)snprintf(slot, sizeof slot, "save-%s", id);
    TEST_ASSERT_TRUE(game_storage_write(slot, text, NULL, 0));
}

void setUp(void) {
    TEST_ASSERT_TRUE(game_storage_list("", remove_slot, NULL));
    s_coins = 0;
    s_fail_export = false;
    g_wall_ms = 1000;
    game_save__set_clocks_for_test(test_mono, test_wall);
    game_save_init();
    game_save_library_config(1, 3, 12);
}
void tearDown(void) {}

void test_create_overwrite_delete(void) {
    char id[24] = {0};
    char err[160] = {0};
    s_coins = 5;
    TEST_ASSERT_TRUE_MESSAGE(
        game_save_library_save(GAME_SAVE_MANUAL, NULL, NULL, "Dock gate", "zone=dock", NULL, 0, id, err, (int)sizeof err),
        err);
    game_save_entry_t list[8];
    TEST_ASSERT_EQUAL_INT(1, game_save_library_list(NULL, list, 8));
    TEST_ASSERT_EQUAL_STRING(id, list[0].id);
    TEST_ASSERT_TRUE(list[0].readable);
    TEST_ASSERT_EQUAL_INT(GAME_SAVE_MANUAL, list[0].kind);
    TEST_ASSERT_EQUAL_STRING("Dock gate", list[0].name);
    TEST_ASSERT_EQUAL_STRING("zone=dock", list[0].meta);
    TEST_ASSERT_EQUAL_INT64(1000, list[0].saved_at_ms);

    g_wall_ms = 2000;
    TEST_ASSERT_TRUE(game_save_library_save(GAME_SAVE_MANUAL, id, NULL, "Renamed", "", NULL, 0, NULL, err, (int)sizeof err));
    TEST_ASSERT_EQUAL_INT(1, game_save_library_list(NULL, list, 8));
    TEST_ASSERT_EQUAL_STRING("Renamed", list[0].name);
    TEST_ASSERT_EQUAL_INT64(2000, list[0].saved_at_ms);

    char second[24] = {0};
    TEST_ASSERT_TRUE(game_save_library_save(GAME_SAVE_MANUAL, NULL, NULL, "Same moment", "", NULL, 0, second, err, (int)sizeof err));
    TEST_ASSERT_NOT_EQUAL(0, strcmp(id, second));
    TEST_ASSERT_EQUAL_INT(2, game_save_library_list(NULL, list, 8));

    TEST_ASSERT_TRUE(game_save_library_delete(id, err, (int)sizeof err));
    TEST_ASSERT_TRUE(game_save_library_delete(second, err, (int)sizeof err));
    TEST_ASSERT_EQUAL_INT(0, game_save_library_list(NULL, list, 8));
}

void test_rings_keep_n_and_drop_oldest(void) {
    char err[160] = {0};
    for (int i = 1; i <= 4; i++) {
        g_wall_ms = 100 * i;
        TEST_ASSERT_TRUE(game_save_library_save(GAME_SAVE_AUTO, NULL, NULL, "auto", "", NULL, 0, NULL, err, (int)sizeof err));
    }
    for (int i = 5; i <= 6; i++) {
        g_wall_ms = 100 * i;
        TEST_ASSERT_TRUE(game_save_library_save(GAME_SAVE_QUICK, NULL, NULL, "quick", "", NULL, 0, NULL, err, (int)sizeof err));
    }
    game_save_entry_t list[8];
    TEST_ASSERT_EQUAL_INT(4, game_save_library_list(NULL, list, 8));
    /* Newest first: the quick save, then autos 400, 300, 200; auto 100 was dropped. */
    TEST_ASSERT_EQUAL_INT(GAME_SAVE_QUICK, list[0].kind);
    TEST_ASSERT_EQUAL_INT64(600, list[0].saved_at_ms);
    TEST_ASSERT_EQUAL_INT64(400, list[1].saved_at_ms);
    TEST_ASSERT_EQUAL_INT64(300, list[2].saved_at_ms);
    TEST_ASSERT_EQUAL_INT64(200, list[3].saved_at_ms);
    for (int i = 1; i < 4; i++) {
        TEST_ASSERT_EQUAL_INT(GAME_SAVE_AUTO, list[i].kind);
    }
    /* A short buffer keeps the newest. */
    TEST_ASSERT_EQUAL_INT(2, game_save_library_list(NULL, list, 2));
    TEST_ASSERT_EQUAL_INT64(600, list[0].saved_at_ms);
    TEST_ASSERT_EQUAL_INT64(400, list[1].saved_at_ms);
}

static void save_in(game_save_kind_t kind, const char *group, int64_t at) {
    char err[160] = {0};
    g_wall_ms = at;
    TEST_ASSERT_TRUE_MESSAGE(game_save_library_save(kind, NULL, group, "s", "", NULL, 0, NULL, err, (int)sizeof err), err);
}

static int count_of(const game_save_entry_t *list, int n, game_save_kind_t kind, const char *group) {
    int count = 0;
    for (int i = 0; i < n; i++) {
        count += list[i].kind == kind && strcmp(list[i].group, group) == 0;
    }
    return count;
}

void test_rings_rotate_within_their_group(void) {
    game_save_library_config(2, 2, 12);
    for (int i = 0; i < 4; i++) {
        save_in(GAME_SAVE_QUICK, "A", 100 + i);
        save_in(GAME_SAVE_AUTO, "A", 200 + i);
    }
    for (int i = 0; i < 4; i++) {
        save_in(GAME_SAVE_QUICK, "B", 300 + i);
        save_in(GAME_SAVE_AUTO, "B", 400 + i);
    }
    game_save_entry_t list[16];
    const int n = game_save_library_list(NULL, list, 16);
    TEST_ASSERT_EQUAL_INT(8, n);
    const char *groups[] = {"A", "B"};
    for (int g = 0; g < 2; g++) {
        TEST_ASSERT_EQUAL_INT(2, count_of(list, n, GAME_SAVE_QUICK, groups[g]));
        TEST_ASSERT_EQUAL_INT(2, count_of(list, n, GAME_SAVE_AUTO, groups[g]));
    }
    /* Group A kept its newest two of each ring: 102/103 and 202/203. */
    for (int i = 0; i < n; i++) {
        if (strcmp(list[i].group, "A") == 0) {
            TEST_ASSERT_TRUE(list[i].saved_at_ms % 100 >= 2);
        }
    }
}

void test_back_to_back_saves_get_distinct_ids(void) {
    save_in(GAME_SAVE_MANUAL, "A", 500);
    save_in(GAME_SAVE_MANUAL, "A", 500);
    game_save_entry_t list[4];
    TEST_ASSERT_EQUAL_INT(2, game_save_library_list(NULL, list, 4));
    TEST_ASSERT_NOT_EQUAL(0, strcmp(list[0].id, list[1].id));
}

void test_corrupt_save_is_an_unreadable_row(void) {
    char err[160] = {0};
    TEST_ASSERT_TRUE(game_save_library_save(GAME_SAVE_MANUAL, NULL, NULL, "good", "", NULL, 0, NULL, err, (int)sizeof err));
    put_raw("mbad", "not a save at all");
    game_save_entry_t list[8];
    TEST_ASSERT_EQUAL_INT(2, game_save_library_list(NULL, list, 8));
    TEST_ASSERT_TRUE(list[0].readable);
    TEST_ASSERT_FALSE(list[1].readable);
    TEST_ASSERT_EQUAL_STRING("mbad", list[1].id);
    TEST_ASSERT_FALSE(game_save_library_load("mbad", err, (int)sizeof err));
    TEST_ASSERT_TRUE(game_save_library_delete("mbad", err, (int)sizeof err));
    TEST_ASSERT_EQUAL_INT(1, game_save_library_list(NULL, list, 8));
}

void test_load_replaces_state_and_writes_resume(void) {
    char id[24] = {0};
    char err[160] = {0};
    s_coins = 5;
    TEST_ASSERT_TRUE(game_save_library_save(GAME_SAVE_MANUAL, NULL, NULL, "five", "", NULL, 0, id, err, (int)sizeof err));
    s_coins = 9;
    TEST_ASSERT_TRUE(game_storage_remove("test_slot", NULL, 0));
    TEST_ASSERT_TRUE_MESSAGE(game_save_library_load(id, err, (int)sizeof err), err);
    TEST_ASSERT_EQUAL_INT(5, s_coins);
    char *resume = NULL;
    TEST_ASSERT_TRUE(game_storage_read("test_slot", &resume, NULL, NULL, 0));
    TEST_ASSERT_NOT_NULL(strstr(resume, "coins"));
    free(resume);
}

/* A library save whose document is this build's export, edited by `edit`. */
static void put_edited_export(const char *id, void (*edit)(cJSON *doc)) {
    char *exported = game_save_export_string(NULL, 0);
    TEST_ASSERT_NOT_NULL(exported);
    cJSON *doc = cJSON_Parse(exported);
    free(exported);
    TEST_ASSERT_NOT_NULL(doc);
    edit(doc);
    char *body = cJSON_PrintUnformatted(doc);
    cJSON_Delete(doc);
    char text[1024];
    (void)snprintf(text, sizeof text, "NTSAVE 1\nkind=manual\nname=edited\nsaved_at=1\n\n%s", body);
    cJSON_free(body);
    put_raw(id, text);
}

static void make_v1_game(cJSON *doc) {
    cJSON *game = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(doc, "features"), "game");
    cJSON_ReplaceItemInObjectCaseSensitive(game, "v", cJSON_CreateNumber(1));
    cJSON_DeleteItemFromObjectCaseSensitive(game, "coins");
    cJSON_AddNumberToObject(game, "gold", 7);
}

static void make_newer_build(cJSON *doc) {
    cJSON_ReplaceItemInObjectCaseSensitive(doc, "save_version", cJSON_CreateNumber(99));
}

void test_load_runs_fragment_migrations(void) {
    char err[160] = {0};
    put_edited_export("mold", make_v1_game);
    TEST_ASSERT_TRUE_MESSAGE(game_save_library_load("mold", err, (int)sizeof err), err);
    TEST_ASSERT_EQUAL_INT(7, s_coins);
}

void test_newer_build_save_is_refused_and_state_untouched(void) {
    char err[160] = {0};
    s_coins = 3;
    put_edited_export("mnew", make_newer_build);
    s_coins = 4;
    TEST_ASSERT_FALSE(game_save_library_load("mnew", err, (int)sizeof err));
    TEST_ASSERT_NOT_NULL(strstr(err, "newer"));
    TEST_ASSERT_EQUAL_INT(4, s_coins);
}

void test_list_skips_side_copies(void) {
    put_raw("mx", "NTSAVE 1\nkind=manual\n\n{}");
    TEST_ASSERT_TRUE(game_storage_write_backup("save-mx", NULL, 0));
    FILE *tmp = fopen(GAME_STORAGE_NATIVE_ROOT "/save-my.json.tmp", "wb");
    TEST_ASSERT_NOT_NULL(tmp);
    fclose(tmp);
    game_save_entry_t list[4];
    TEST_ASSERT_EQUAL_INT(1, game_save_library_list(NULL, list, 4));
    TEST_ASSERT_EQUAL_STRING("mx", list[0].id);
    TEST_ASSERT_EQUAL_INT(0, remove(GAME_STORAGE_NATIVE_ROOT "/save-mx.bak"));
    TEST_ASSERT_EQUAL_INT(0, remove(GAME_STORAGE_NATIVE_ROOT "/save-my.json.tmp"));
}

void test_multiline_name_is_refused(void) {
    char err[160] = {0};
    TEST_ASSERT_FALSE(game_save_library_save(GAME_SAVE_MANUAL, NULL, NULL, "a\nb", "", NULL, 0, NULL, err, (int)sizeof err));
    game_save_entry_t list[2];
    TEST_ASSERT_EQUAL_INT(0, game_save_library_list(NULL, list, 2));
}

static int s_thumb_len;

static void make_thumb(uint8_t *buf, int n) {
    for (int i = 0; i < n; i++) {
        buf[i] = (uint8_t)(i * 37 + 11);
    }
}

void test_thumb_round_trips_and_follows_its_save(void) {
    char id[24] = {0};
    char err[160] = {0};
    for (int n = 1; n <= 7; n++) { /* every padding shape */
        uint8_t in[7], out[16];
        make_thumb(in, n);
        TEST_ASSERT_TRUE_MESSAGE(game_save_library_save(GAME_SAVE_MANUAL, NULL, NULL, "t", "", in, n, id, err, (int)sizeof err), err);
        game_save_entry_t list[2];
        TEST_ASSERT_EQUAL_INT(1, game_save_library_list(NULL, list, 2));
        TEST_ASSERT_TRUE(list[0].has_thumb);
        TEST_ASSERT_TRUE(game_save_library_thumb(id, out, (int)sizeof out, &s_thumb_len, err, (int)sizeof err));
        TEST_ASSERT_EQUAL_INT(n, s_thumb_len);
        TEST_ASSERT_EQUAL_MEMORY(in, out, n);
        TEST_ASSERT_FALSE(game_save_library_thumb(id, out, n - 1, &s_thumb_len, err, (int)sizeof err) && n > 1);
        TEST_ASSERT_TRUE(game_save_library_delete(id, err, (int)sizeof err));
        TEST_ASSERT_FALSE(game_save_library_thumb(id, out, (int)sizeof out, &s_thumb_len, err, (int)sizeof err));
    }
}

void test_save_without_thumb_has_none(void) {
    char id[24] = {0};
    char err[160] = {0};
    uint8_t out[8];
    TEST_ASSERT_TRUE(game_save_library_save(GAME_SAVE_MANUAL, NULL, NULL, "n", "", NULL, 0, id, err, (int)sizeof err));
    game_save_entry_t list[2];
    TEST_ASSERT_EQUAL_INT(1, game_save_library_list(NULL, list, 2));
    TEST_ASSERT_FALSE(list[0].has_thumb);
    TEST_ASSERT_FALSE(game_save_library_thumb(id, out, (int)sizeof out, &s_thumb_len, err, (int)sizeof err));
}

void test_ring_rotation_replaces_thumb(void) {
    char err[160] = {0};
    uint8_t a[4] = {1, 2, 3, 4}, b[2] = {9, 8}, out[8];
    char id[24] = {0};
    g_wall_ms = 100;
    TEST_ASSERT_TRUE(game_save_library_save(GAME_SAVE_QUICK, NULL, NULL, "q", "", a, 4, id, err, (int)sizeof err));
    g_wall_ms = 200;
    TEST_ASSERT_TRUE(game_save_library_save(GAME_SAVE_QUICK, NULL, NULL, "q", "", b, 2, NULL, err, (int)sizeof err));
    game_save_entry_t list[4];
    TEST_ASSERT_EQUAL_INT(1, game_save_library_list(NULL, list, 4));
    TEST_ASSERT_TRUE(game_save_library_thumb(list[0].id, out, (int)sizeof out, &s_thumb_len, err, (int)sizeof err));
    TEST_ASSERT_EQUAL_INT(2, s_thumb_len);
    TEST_ASSERT_EQUAL_MEMORY(b, out, 2);
}

void test_unknown_header_key_still_parses(void) {
    char err[160] = {0};
    s_coins = 3;
    char id[24] = {0};
    uint8_t in[3] = {5, 6, 7}, out[8];
    TEST_ASSERT_TRUE(game_save_library_save(GAME_SAVE_MANUAL, NULL, NULL, "k", "", in, 3, id, err, (int)sizeof err));
    char slot[40];
    (void)snprintf(slot, sizeof slot, "save-%s", id);
    char *text = NULL;
    TEST_ASSERT_TRUE(game_storage_read(slot, &text, NULL, NULL, 0));
    const char *first = strchr(text, '\n') + 1;
    char *edited = malloc(strlen(text) + 32U);
    (void)snprintf(edited, strlen(text) + 32U, "NTSAVE 1\nfuture=whatever 1\n%s", first);
    TEST_ASSERT_TRUE(game_storage_write(slot, edited, NULL, 0));
    free(edited);
    free(text);
    game_save_entry_t list[2];
    TEST_ASSERT_EQUAL_INT(1, game_save_library_list(NULL, list, 2));
    TEST_ASSERT_TRUE(list[0].readable);
    TEST_ASSERT_TRUE(list[0].has_thumb);
    TEST_ASSERT_TRUE(game_save_library_thumb(id, out, (int)sizeof out, &s_thumb_len, err, (int)sizeof err));
    s_coins = 0;
    TEST_ASSERT_TRUE_MESSAGE(game_save_library_load(id, err, (int)sizeof err), err);
    TEST_ASSERT_EQUAL_INT(3, s_coins);
}

void test_corrupt_thumb_does_not_break_list(void) {
    char err[160] = {0};
    enum { HUGE_LEN = 200000 };
    char *junk = malloc(HUGE_LEN + 1);
    memset(junk, '!', HUGE_LEN);
    junk[HUGE_LEN] = '\0';
    char *raw = malloc(HUGE_LEN + 200);
    (void)snprintf(raw, HUGE_LEN + 200, "NTSAVE 1\nkind=manual\nname=bad\nthumb=%s\n\n{}", junk);
    put_raw("mjunk", raw);
    free(raw);
    free(junk);
    uint8_t out[8];
    game_save_entry_t list[2];
    TEST_ASSERT_EQUAL_INT(1, game_save_library_list(NULL, list, 2));
    TEST_ASSERT_TRUE(list[0].readable);
    TEST_ASSERT_EQUAL_STRING("bad", list[0].name);
    TEST_ASSERT_FALSE(game_save_library_thumb("mjunk", out, (int)sizeof out, &s_thumb_len, err, (int)sizeof err));
}

/* F9's question: the newest quick save of one playthrough, past any number of newer saves. */
void test_newest_finds_its_group_behind_newer_saves(void) {
    game_save_entry_t e;
    TEST_ASSERT_FALSE(game_save_library_any());
    TEST_ASSERT_FALSE(game_save_library_newest(GAME_SAVE_QUICK, "A", &e));
    put_raw("broken", "not a save");
    TEST_ASSERT_TRUE(game_save_library_any());
    game_save_library_config(2, 3, 12);
    save_in(GAME_SAVE_QUICK, "A", 100);
    save_in(GAME_SAVE_QUICK, "A", 110);
    save_in(GAME_SAVE_QUICK, "B", 120);
    for (int i = 0; i < 4; i++) {
        save_in(GAME_SAVE_MANUAL, "A", 200 + i);
    }
    game_save_entry_t list[2];
    TEST_ASSERT_EQUAL_INT(2, game_save_library_list(NULL, list, 2));
    TEST_ASSERT_TRUE(game_save_library_newest(GAME_SAVE_QUICK, "A", &e));
    TEST_ASSERT_EQUAL_INT64(110, e.saved_at_ms);
    TEST_ASSERT_TRUE(game_save_library_newest(GAME_SAVE_QUICK, "B", &e));
    TEST_ASSERT_EQUAL_INT64(120, e.saved_at_ms);
    TEST_ASSERT_FALSE(game_save_library_newest(GAME_SAVE_AUTO, "A", &e));
}

/* Defeat's question: whether one playthrough has a save, past any number of newer saves of others. */
void test_list_of_a_group_sees_past_newer_groups(void) {
    save_in(GAME_SAVE_MANUAL, "A", 100);
    for (int i = 0; i < 4; i++) {
        save_in(GAME_SAVE_MANUAL, "B", 200 + i);
    }
    put_raw("broken", "not a save");
    game_save_entry_t list[2];
    TEST_ASSERT_EQUAL_INT(1, game_save_library_list("A", list, 2));
    TEST_ASSERT_EQUAL_INT64(100, list[0].saved_at_ms);
    TEST_ASSERT_EQUAL_INT(2, game_save_library_list("B", list, 2));
    TEST_ASSERT_EQUAL_INT64(203, list[0].saved_at_ms);
    TEST_ASSERT_EQUAL_INT(0, game_save_library_list("C", list, 2));
}

/* New games leave their rings behind; past ring_total the oldest rings of other playthroughs go, manual saves stay. */
void test_rings_of_all_groups_are_capped(void) {
    game_save_library_config(1, 2, 4);
    save_in(GAME_SAVE_MANUAL, "A", 50);
    save_in(GAME_SAVE_QUICK, "A", 100);
    save_in(GAME_SAVE_AUTO, "A", 110);
    save_in(GAME_SAVE_AUTO, "A", 120);
    save_in(GAME_SAVE_QUICK, "B", 200);
    save_in(GAME_SAVE_AUTO, "B", 210);
    game_save_entry_t list[16];
    int n = game_save_library_list(NULL, list, 16);
    TEST_ASSERT_EQUAL_INT(5, n);
    TEST_ASSERT_EQUAL_INT(0, count_of(list, n, GAME_SAVE_QUICK, "A"));
    TEST_ASSERT_EQUAL_INT(2, count_of(list, n, GAME_SAVE_AUTO, "A"));
    save_in(GAME_SAVE_AUTO, "B", 220);
    n = game_save_library_list(NULL, list, 16);
    TEST_ASSERT_EQUAL_INT(5, n);
    TEST_ASSERT_EQUAL_INT(1, count_of(list, n, GAME_SAVE_AUTO, "A"));
    TEST_ASSERT_EQUAL_INT64(120, list[n - 2].saved_at_ms);
    /* A group's own rings are never taken to make room: with no other ring left they stay at their keep. */
    game_save_library_config(1, 2, 2);
    save_in(GAME_SAVE_AUTO, "B", 230);
    n = game_save_library_list(NULL, list, 16);
    TEST_ASSERT_EQUAL_INT(4, n);
    TEST_ASSERT_EQUAL_INT(1, count_of(list, n, GAME_SAVE_MANUAL, "A"));
    TEST_ASSERT_EQUAL_INT(1, count_of(list, n, GAME_SAVE_QUICK, "B"));
    TEST_ASSERT_EQUAL_INT(2, count_of(list, n, GAME_SAVE_AUTO, "B"));
}

/* A save that fails to export or write leaves every other playthrough's rings in place. */
void test_failed_save_evicts_nothing(void) {
    game_save_library_config(1, 2, 2);
    save_in(GAME_SAVE_QUICK, "A", 100);
    save_in(GAME_SAVE_AUTO, "A", 110);
    s_fail_export = true;
    char err[160] = {0};
    g_wall_ms = 200;
    TEST_ASSERT_FALSE(game_save_library_save(GAME_SAVE_AUTO, NULL, "B", "s", "", NULL, 0, NULL, err, (int)sizeof err));
    game_save_entry_t list[4];
    TEST_ASSERT_EQUAL_INT(2, game_save_library_list("A", list, 4));
}

int main(void) {
    game_save_register_fragment(&s_game);
    UNITY_BEGIN();
    RUN_TEST(test_create_overwrite_delete);
    RUN_TEST(test_rings_keep_n_and_drop_oldest);
    RUN_TEST(test_rings_rotate_within_their_group);
    RUN_TEST(test_back_to_back_saves_get_distinct_ids);
    RUN_TEST(test_corrupt_save_is_an_unreadable_row);
    RUN_TEST(test_load_replaces_state_and_writes_resume);
    RUN_TEST(test_load_runs_fragment_migrations);
    RUN_TEST(test_newer_build_save_is_refused_and_state_untouched);
    RUN_TEST(test_list_skips_side_copies);
    RUN_TEST(test_multiline_name_is_refused);
    RUN_TEST(test_thumb_round_trips_and_follows_its_save);
    RUN_TEST(test_save_without_thumb_has_none);
    RUN_TEST(test_ring_rotation_replaces_thumb);
    RUN_TEST(test_unknown_header_key_still_parses);
    RUN_TEST(test_corrupt_thumb_does_not_break_list);
    RUN_TEST(test_newest_finds_its_group_behind_newer_saves);
    RUN_TEST(test_list_of_a_group_sees_past_newer_groups);
    RUN_TEST(test_rings_of_all_groups_are_capped);
    RUN_TEST(test_failed_save_evicts_nothing);
    return UNITY_END();
}
